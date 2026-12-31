/*
	Copyright (c) 2017-2020 ByteBit

	This file is part of KyroSpades.

	KyroSpades is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	KyroSpades is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with KyroSpades.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "updater.h"

#include "common.h"
#include "file.h"
#include "httpclient.h"
#include "log.h"
#include "parson.h"
#include "window.h"
#include "zip.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
	#include <windows.h>
	#include <process.h>
#else
	#include <dirent.h>
	#include <fcntl.h>
	#include <limits.h>
	#include <sys/stat.h>
	#include <sys/types.h>
	#include <sys/wait.h>
	#include <unistd.h>
#endif

#ifdef OS_APPLE
	#include <mach-o/dyld.h>
#endif

#define UPDATER_REPO "Kyrope01/KyroSpades"
#define UPDATER_API_BASE "https://api.github.com/repos/" UPDATER_REPO
#define UPDATER_RELEASE_TAG "release"
#define UPDATER_RELEASE_PAGE "https://github.com/" UPDATER_REPO "/releases/tag/" UPDATER_RELEASE_TAG

/* How often the release is checked in the background. The GitHub API
   allows 60 unauthenticated requests per hour and address, so the check
   has to be rare. */
#define UPDATER_CHECK_INTERVAL_SECONDS (15 * 60)

/* How long after an update the client waits before it checks again. The
   published release can be newer than the commit it was built from, so
   without this a freshly updated client would offer the same update
   again. */
#define UPDATER_AFTER_UPDATE_DELAY_SECONDS (10 * 60)

/* How far the first check is spread out. Every client that starts at the
   same moment must not ask the GitHub API at the same moment: the limit
   is 60 unauthenticated requests per hour and address, and the clients
   behind one address share it. The spread is also the phase of the
   checks that follow, so it keeps the requests of the clients apart for
   as long as the game runs. */
#define UPDATER_FIRST_CHECK_SPREAD_SECONDS (3 * 60)

/* The staging area lives next to the other writable game directories. */
#define UPDATER_STAGING_DIR "cache/update"

/* The published release the last check found. */
struct updater_release {
	char asset_name[256];
	char download_url[1024];
	char sha256[65];
	long long size;
	long release_time;
};

/* ── Shared state ──────────────────────────────────────────────────────── */

static pthread_t updater_thread;
static int updater_thread_started = 0;
static int updater_thread_running = 1;
static int updater_check_requested = 0;
static int updater_update_requested = 0;
static int updater_delay_first_check = 0;
/* Set when the update was applied and the game has to close. */
static int updater_exit_wanted = 0;

static pthread_mutex_t updater_lock = PTHREAD_MUTEX_INITIALIZER;
static updater_status updater_current;

static struct updater_release updater_release_info;
static int updater_release_known = 0;
/* A parsed release is not necessarily an update. This is set only after a
   successful check establishes that it is newer and safe to install. */
static int updater_release_offerable = 0;
/* The digest of the release that was installed, so that it is never
   offered again. */
static char updater_installed_digest[80] = {0};

static void updater_set_state(updater_state state, const char* message) {
	pthread_mutex_lock(&updater_lock);
	updater_current.state = state;
	if(message)
		snprintf(updater_current.message, sizeof(updater_current.message), "%s", message);
	updater_current.has_update = (state == UPDATER_AVAILABLE || state == UPDATER_DOWNLOADING || state == UPDATER_INSTALLING);
	pthread_mutex_unlock(&updater_lock);
}

/* Remembers the release that was installed, so that it is never offered
   again. This is only called when the install really worked: a release
   that was remembered before it failed would hide itself, and the
   update could never be tried again. */
static void updater_mark_installed(const char* digest) {
	if(!digest || !*digest)
		return;
	pthread_mutex_lock(&updater_lock);
	snprintf(updater_installed_digest, sizeof(updater_installed_digest), "%s", digest);
	updater_release_offerable = 0;
	pthread_mutex_unlock(&updater_lock);
}

/* ── Small helpers ─────────────────────────────────────────────────────── */

/* ASCII case folding. The asset names, platform keys and digests the
   updater matches are ASCII, and every comparison in this file folds the
   same way; the rule lives here once instead of being written out again
   for each side of a pair. */
static char updater_ascii_lower(char c) {
	return (c >= 'A' && c <= 'Z') ? (char) (c - 'A' + 'a') : c;
}

static int updater_contains_ci(const char* haystack, const char* needle) {
	if(!haystack || !needle)
		return 0;
	size_t needle_length = strlen(needle);
	if(needle_length == 0)
		return 1;
	for(const char* p = haystack; *p; p++) {
		size_t i = 0;
		while(i < needle_length && updater_ascii_lower(p[i]) == updater_ascii_lower(needle[i]))
			i++;
		if(i == needle_length)
			return 1;
	}
	return 0;
}

static int updater_equals_ci(const char* a, const char* b) {
	if(!a || !b)
		return 0;
	/* Two empty texts are not the same release: a release without a
	   checksum must never match another one without a checksum. */
	if(!a[0] || !b[0])
		return 0;
	return updater_contains_ci(a, b) && strlen(a) == strlen(b);
}

static int updater_ends_with_ci(const char* text, const char* suffix) {
	if(!text || !suffix)
		return 0;
	size_t text_length = strlen(text);
	size_t suffix_length = strlen(suffix);
	if(suffix_length > text_length)
		return 0;
	return updater_contains_ci(text + text_length - suffix_length, suffix);
}

/* The number of days between the epoch and a civil date. This is the
   algorithm from Howard Hinnant's "chrono-Compatible Low-Level Date
   Algorithms", and it avoids the timezone dependent mktime(). */
static long updater_days_from_civil(int year, unsigned month, unsigned day) {
	year -= month <= 2;
	const long era = (year >= 0 ? year : year - 399) / 400;
	const unsigned year_of_era = (unsigned) (year - era * 400);
	const unsigned day_of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
	const unsigned day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
	return era * 146097L + (long) day_of_era - 719468L;
}

long updater_parse_timestamp(const char* text) {
	if(!text)
		return 0;
	int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
	if(sscanf(text, "%d-%d-%dT%d:%d:%d", &year, &month, &day, &hour, &minute, &second) != 6)
		return 0;
	if(month < 1 || month > 12 || day < 1 || day > 31)
		return 0;
	if(hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 60)
		return 0;
	return updater_days_from_civil(year, (unsigned) month, (unsigned) day) * 86400L + hour * 3600L + minute * 60L + second;
}

int updater_asset_matches_platform(const char* asset_name, const char* platform) {
	if(!asset_name || !platform)
		return 0;
	if(!strcmp(platform, "windows"))
		return updater_ends_with_ci(asset_name, ".zip") && updater_contains_ci(asset_name, "windows");
	if(!strcmp(platform, "linux"))
		return updater_ends_with_ci(asset_name, ".zip") && updater_contains_ci(asset_name, "linux");
	if(!strcmp(platform, "macos"))
		return updater_ends_with_ci(asset_name, ".zip") &&
			(updater_contains_ci(asset_name, "macos") || updater_contains_ci(asset_name, "mac os") || updater_contains_ci(asset_name, "macosx"));
	if(!strcmp(platform, "android"))
		return updater_ends_with_ci(asset_name, ".apk") && updater_contains_ci(asset_name, "android");
	if(!strcmp(platform, "ios"))
		return updater_ends_with_ci(asset_name, ".ipa") && updater_contains_ci(asset_name, "ios");
	return 0;
}

/* ── The build identity ────────────────────────────────────────────────── */

static updater_local_build updater_local;

const updater_local_build* updater_local_identity(void) {
	return &updater_local;
}

const char* updater_platform_key(void) {
#if defined(__ANDROID__)
	return "android";
#elif defined(OS_IOS)
	return "ios";
#elif defined(OS_APPLE)
	return "macos";
#elif defined(_WIN32)
	return "windows";
#else
	return "linux";
#endif
}

const char* updater_release_page_url(void) {
	return UPDATER_RELEASE_PAGE;
}

int updater_can_install(void) {
	/* iOS cannot install an application by itself: the published build is
	   unsigned and the App Store rules forbid downloading code. The button
	   opens the release page there instead. */
	return strcmp(updater_platform_key(), "ios") != 0;
}

int updater_release_is_newer(const updater_local_build* local, const updater_remote_build* remote) {
	if(!local || !remote)
		return 0;

	int local_commit_known = local->commit[0] != 0 && strcmp(local->commit, "?") != 0;
	if(local_commit_known && remote->have_commit && remote->commit[0]) {
		/* Both builds are identified: the same commit means the same
		   build, no matter when the release was published. */
		if(!strcmp(local->commit, remote->commit))
			return 0;
	}

	long reference = local->commit_time > 0 ? local->commit_time : local->build_time;

	/* The published build is the better reference: a release is
	   published some time after its build was made, so comparing
	   against the publish time would call a client that was built
	   from the very same commit newer than the release. */
	long remote_time = remote->build_time > 0 ? remote->build_time : remote->release_time;

	if(reference > 0 && remote_time > 0 && remote_time <= reference) {
		/* The published build is older than the commit this client
		   was built from, so this client is newer than the release. */
		return 0;
	}
	return 1;
}

/* ── Talking to GitHub ─────────────────────────────────────────────────── */

static void updater_user_agent(char* out, size_t out_size) {
	/* The GitHub API rejects requests without a user agent. */
	snprintf(out, out_size, "KyroSpades/%s", GIT_COMMIT_HASH);
}

/* Whether the game is closing and the transfer is not wanted any more.

   The worker is joined when the game closes, so a request that is still
   running would hold the game up until it times out. The callback is
   asked while the body is read, so a request that is in flight gives up
   as soon as the game says goodbye. */
static int updater_should_abort(void* user) {
	(void) user;
	pthread_mutex_lock(&updater_lock);
	int running = updater_thread_running;
	pthread_mutex_unlock(&updater_lock);
	return !running;
}

/* Fills the options of a request to GitHub: the API refuses requests
   without a user agent, and the transfer has to be able to give up when
   the game is closing. */
static void updater_http_options(httpclient_options* opts, char* user_agent, size_t user_agent_size) {
	httpclient_options_init(opts);
	updater_user_agent(user_agent, user_agent_size);
	opts->user_agent = user_agent;
	opts->should_abort = updater_should_abort;
}

/* Writes a unix time as the timestamp GitHub uses ("2026-11-29T06:14:21Z"). */
static void updater_format_timestamp(long time_value, char* out, size_t out_size) {
	time_t value = (time_t) time_value;
	struct tm parts;
#ifdef _WIN32
	if(gmtime_s(&parts, &value) != 0) {
		snprintf(out, out_size, "1970-01-01T00:00:00Z");
		return;
	}
#else
	if(!gmtime_r(&value, &parts)) {
		snprintf(out, out_size, "1970-01-01T00:00:00Z");
		return;
	}
#endif
	if(!strftime(out, out_size, "%Y-%m-%dT%H:%M:%SZ", &parts))
		snprintf(out, out_size, "1970-01-01T00:00:00Z");
}

/* Finds when a commit was made.

   The time the workflow run finished is not the time the build was made:
   the run uploads the assets at the end, long after the code was
   written. The date of the commit itself is what the running client
   knows as well -- KYROSPADES_COMMIT_TIME comes from "git show
   --format=%ct" -- so the two can be compared exactly. */
static int updater_fetch_commit_time(const char* commit, long* out_time) {
	char err[256] = {0};
	char url[512];
	if(!commit || !*commit)
		return -1;
	snprintf(url, sizeof(url), "%s/commits/%s", UPDATER_API_BASE, commit);

	httpclient_options opts;
	char user_agent[128];
	updater_http_options(&opts, user_agent, sizeof(user_agent));

	httpclient_response response;
	if(httpclient_get(url, &opts, &response, err, sizeof(err)) != 0) {
		log_info("updater: could not read the commit: %s", err);
		return -1;
	}

	JSON_Value* root = json_parse_string((const char*) response.body);
	httpclient_response_free(&response);
	if(!root) {
		log_info("updater: the commit could not be parsed");
		return -1;
	}

	long time_value = 0;
	JSON_Object* root_object = json_value_get_object(root);
	JSON_Object* commit_object = json_object_get_object(root_object, "commit");
	JSON_Object* committer = json_object_get_object(commit_object, "committer");
	const char* date = json_object_get_string(committer, "date");
	if(date)
		time_value = updater_parse_timestamp(date);

	json_value_free(root);

	if(time_value <= 0)
		return -1;
	if(out_time)
		*out_time = time_value;
	return 0;
}

/* Finds the commit the published release was built from.

   The release uses a rolling tag, so the tag says nothing about the build.
   The workflow run that produced the release does: its head commit is the
   commit that was compiled. The run is found by looking for the completed
   release workflow whose finishing time is closest to the moment the
   release was published. A platform job can fail while the release job
   still succeeds, so the overall run conclusion must not be required to
   be "success".

   The finishing time of that run is also when the published build was
   made, which is what the comparison against the running build uses. */
static int updater_fetch_remote_commit(long release_time, char* out_commit, size_t out_size, long* out_build_time) {
	char err[256] = {0};
	char url[512];
	/* The event is not filtered: the release workflow is started by hand
	   (workflow_dispatch), but a push trigger would work just as well.
	   Completed runs are searched, including partially successful ones:
	   a failed platform job does not stop the release job from publishing
	   the other platforms.

	   Only the runs around the moment the release was published are
	   asked for. That keeps the list short and keeps the run of an old
	   release findable when many runs happened since. */
	if(release_time > 0) {
		char from[32];
		char to[32];
		/* A run starts before it publishes the release, and it may
		   take a while, so the window is wide on that side. */
		updater_format_timestamp(release_time - 6 * 60 * 60, from, sizeof(from));
		updater_format_timestamp(release_time + 2 * 60 * 60, to, sizeof(to));
		snprintf(url, sizeof(url), "%s/actions/runs?status=completed&branch=main&per_page=100&created=%s..%s",
			UPDATER_API_BASE, from, to);
	} else {
		snprintf(url, sizeof(url), "%s/actions/runs?status=completed&branch=main&per_page=100", UPDATER_API_BASE);
	}

	httpclient_options opts;
	char user_agent[128];
	updater_http_options(&opts, user_agent, sizeof(user_agent));

	httpclient_response response;
	if(httpclient_get(url, &opts, &response, err, sizeof(err)) != 0) {
		log_warn("updater: could not read the workflow runs: %s", err);
		return -1;
	}

	JSON_Value* root = json_parse_string((const char*) response.body);
	httpclient_response_free(&response);
	if(!root) {
		log_warn("updater: the workflow run list could not be parsed");
		return -1;
	}

	JSON_Object* root_object = json_value_get_object(root);
	JSON_Array* runs = json_object_get_array(root_object, "workflow_runs");
	int count = runs ? (int) json_array_get_count(runs) : 0;

	char best_commit[64] = {0};
	long best_difference = -1;
	long best_time = 0;

	for(int i = 0; i < count; i++) {
		JSON_Object* run = json_array_get_object(runs, i);
		if(!run)
			continue;
		const char* head_sha = json_object_get_string(run, "head_sha");
		const char* updated_at = json_object_get_string(run, "updated_at");
		if(!head_sha || !*head_sha || !updated_at)
			continue;

		long run_time = updater_parse_timestamp(updated_at);
		if(run_time <= 0 || release_time <= 0)
			continue;

		long difference = run_time - release_time;
		if(difference < 0)
			difference = -difference;

		/* Only the release workflow identifies the assets. Match its name
		   rather than one exact path so moving/renaming its folder does not
		   silently disable automatic updates. Unrelated workflows are still
		   never accepted as evidence. */
		const char* path = json_object_get_string(run, "path");
		const char* name = json_object_get_string(run, "name");
		int release_workflow = (path && updater_contains_ci(path, "Build KS Win Linux Mac Android"))
			|| (name && updater_contains_ci(name, "Build KS Win Linux Mac Android"));
		if(!release_workflow)
			continue;

		if(best_difference < 0 || difference < best_difference) {
			best_difference = difference;
			best_time = run_time;
			snprintf(best_commit, sizeof(best_commit), "%s", head_sha);
		}
	}

	json_value_free(root);

	/* A run that finished hours away from the release was not the one
	   that produced it. */
	if(!best_commit[0] || best_difference > 2 * 60 * 60) {
		log_info("updater: no workflow run matches the release, the commit stays unknown");
		return -1;
	}

	snprintf(out_commit, out_size, "%s", best_commit);
	if(out_build_time) {
		/* The build was made when the commit was made, not when the
		   run finished and the assets were uploaded. */
		long commit_time = 0;
		if(updater_fetch_commit_time(best_commit, &commit_time) == 0)
			*out_build_time = commit_time;
		else
			*out_build_time = best_time;
	}
	return 0;
}

/* Reads the release the repository publishes and picks the asset for this
   platform. */
static int updater_fetch_release(struct updater_release* release, char* err, size_t err_size) {
	memset(release, 0, sizeof(*release));

	char url[512];
	snprintf(url, sizeof(url), "%s/releases/tags/%s", UPDATER_API_BASE, UPDATER_RELEASE_TAG);

	httpclient_options opts;
	char user_agent[128];
	updater_http_options(&opts, user_agent, sizeof(user_agent));

	httpclient_response response;
	if(httpclient_get(url, &opts, &response, err, err_size) != 0)
		return -1;

	JSON_Value* root = json_parse_string((const char*) response.body);
	httpclient_response_free(&response);
	if(!root) {
		snprintf(err, err_size, "the release could not be parsed");
		return -1;
	}

	JSON_Object* release_object = json_value_get_object(root);
	if(!release_object) {
		json_value_free(root);
		snprintf(err, err_size, "the release is not an object");
		return -1;
	}

	long release_time = 0;
	long published_time = 0;
	long release_updated = 0;
	const char* updated_at = json_object_get_string(release_object, "updated_at");
	const char* published_at = json_object_get_string(release_object, "published_at");
	if(updated_at)
		release_updated = updater_parse_timestamp(updated_at);
	if(published_at)
		published_time = updater_parse_timestamp(published_at);

	const char* platform = updater_platform_key();
	JSON_Array* assets = json_object_get_array(release_object, "assets");
	int asset_count = assets ? (int) json_array_get_count(assets) : 0;
	int found = 0;

	for(int i = 0; i < asset_count; i++) {
		JSON_Object* asset = json_array_get_object(assets, i);
		if(!asset)
			continue;
		const char* name = json_object_get_string(asset, "name");
		if(!name || !updater_asset_matches_platform(name, platform))
			continue;

		const char* download_url = json_object_get_string(asset, "browser_download_url");
		if(!download_url || !*download_url)
			continue;

		snprintf(release->asset_name, sizeof(release->asset_name), "%s", name);
		snprintf(release->download_url, sizeof(release->download_url), "%s", download_url);

		/* The digest is the only checksum GitHub publishes for an
		   asset, and it is the hash of the file itself. */
		const char* digest = json_object_get_string(asset, "digest");
		if(digest && !strncmp(digest, "sha256:", 7))
			snprintf(release->sha256, sizeof(release->sha256), "%s", digest + 7);
		else if(digest && strlen(digest) == 64)
			snprintf(release->sha256, sizeof(release->sha256), "%s", digest);

		release->size = (long long) json_object_get_number(asset, "size");

		const char* asset_updated = json_object_get_string(asset, "updated_at");
		if(asset_updated) {
			long parsed = updater_parse_timestamp(asset_updated);
			if(parsed > release_time)
				release_time = parsed;
		}

		found = 1;
		break;
	}

	/* Editing the release notes bumps the release's own updated_at long
	   after the build ran. Use the uploaded asset's timestamp for build
	   identity, then the publication time, and only fall back to the
	   release updated_at when neither exists. */
	if(release_time <= 0)
		release_time = published_time > 0 ? published_time : release_updated;

	json_value_free(root);

	if(!found) {
		snprintf(err, err_size, "the release has no %s build", platform);
		return -1;
	}

	release->release_time = release_time;
	if(release_time <= 0) {
		snprintf(err, err_size, "the release has no usable timestamp");
		return -1;
	}
	return 0;
}

/* ── The background check ──────────────────────────────────────────────── */

/* The commit of the published build, and the key it belongs to. The
   commit only changes when a new release is published, so it is
   remembered together with a key that describes the release. That keeps
   the background check down to a single API request.

   The key has to hold the whole name of the asset (255 bytes), the whole
   checksum (64 bytes) and the time of the release. A key that was cut
   short would let two different releases look the same, and the commit
   of the older one would be used for the newer one. */
#define UPDATER_CACHE_KEY_SIZE 384
static char updater_cached_key[UPDATER_CACHE_KEY_SIZE] = {0};
static char updater_cached_commit[64] = {0};
static long updater_cached_build_time = 0;
static int updater_cached_commit_valid = 0;

/* Finds the commit the published build was made from, and remembers it.

   The key is only remembered when the lookup worked. A lookup that failed
   (a hiccup of the network, the rate limit of the API) has to be tried
   again: without the commit the client cannot tell that it is the
   published build, and it would be offered the release it just installed,
   again and again. */
static int updater_lookup_remote_commit(long release_time, const char* asset_name, const char* digest, char* out_commit, size_t out_size, long* out_build_time) {
	char key[UPDATER_CACHE_KEY_SIZE];
	int length = snprintf(key, sizeof(key), "%s|%s|%ld", asset_name ? asset_name : "", digest ? digest : "", release_time);
	if(length < 0 || (size_t) length >= sizeof(key)) {
		/* The key does not fit, so it cannot be used to tell the
		   releases apart. Nothing is remembered, and the next check
		   looks the commit up again. */
		updater_cached_commit_valid = 0;
		updater_cached_build_time = 0;
		return -1;
	}

	if(!updater_cached_commit_valid || strcmp(updater_cached_key, key) != 0) {
		char commit[64] = {0};
		long build_time = 0;
		if(updater_fetch_remote_commit(release_time, commit, sizeof(commit), &build_time) != 0) {
			/* The lookup failed, so the key is not remembered and
			   the next check tries again. */
			updater_cached_commit_valid = 0;
			updater_cached_build_time = 0;
			return -1;
		}
		snprintf(updater_cached_key, sizeof(updater_cached_key), "%s", key);
		snprintf(updater_cached_commit, sizeof(updater_cached_commit), "%s", commit);
		updater_cached_build_time = build_time;
		updater_cached_commit_valid = 1;
	}

	snprintf(out_commit, out_size, "%s", updater_cached_commit);
	if(out_build_time)
		*out_build_time = updater_cached_build_time;
	return 0;
}

static void updater_run_check(void) {
	char err[512] = {0};
	struct updater_release release;

	updater_set_state(UPDATER_CHECKING, "checking for updates");

	if(updater_fetch_release(&release, err, sizeof(err)) != 0) {
		log_info("updater: the release check failed: %s", err);
		/* Only a release that a previous check proved installable stays
		   available. Merely having seen a release is not enough: it may
		   already be installed, older, or the build currently running. */
		pthread_mutex_lock(&updater_lock);
		int known = updater_release_known;
		int offerable = updater_release_offerable;
		pthread_mutex_unlock(&updater_lock);
		if(offerable)
			updater_set_state(UPDATER_AVAILABLE, err);
		else if(known)
			updater_set_state(UPDATER_FAILED, err);
		else
			updater_set_state(UPDATER_IDLE, err);
		return;
	}

	char commit[64] = {0};
	long build_time = 0;
	if(updater_lookup_remote_commit(release.release_time, release.asset_name, release.sha256, commit, sizeof(commit), &build_time) != 0) {
		/* The timestamp fallback is only safe for a client that has no
		   commit identity of its own. An identified client is guarded
		   below so it cannot be offered the build it is already running. */
		commit[0] = 0;
		build_time = 0;
	}

	updater_remote_build remote;
	memset(&remote, 0, sizeof(remote));
	remote.release_time = release.release_time;
	remote.build_time = build_time;
	if(commit[0]) {
		snprintf(remote.commit, sizeof(remote.commit), "%s", commit);
		remote.have_commit = 1;
	}

	int newer = updater_release_is_newer(&updater_local, &remote);

	/* The release that was just installed is never offered again, even
	   when the commit of the published build could not be found. */
	pthread_mutex_lock(&updater_lock);
	int already_installed = updater_installed_digest[0] && updater_equals_ci(updater_installed_digest, release.sha256);
	pthread_mutex_unlock(&updater_lock);
	if(already_installed)
		newer = 0;

	int local_commit_known = updater_local.commit[0] && strcmp(updater_local.commit, "?");
	if(newer && !commit[0] && local_commit_known) {
		/* A publication timestamp is later than the commit it publishes,
		   including when both describe the build already running. Without
		   the remote commit there is no safe automatic update decision. */
		pthread_mutex_lock(&updater_lock);
		updater_release_info = release;
		updater_release_known = 1;
		updater_release_offerable = 0;
		pthread_mutex_unlock(&updater_lock);
		updater_set_state(UPDATER_FAILED, "the published build could not be identified; try again later");
		return;
	}

	pthread_mutex_lock(&updater_lock);
	updater_release_info = release;
	updater_release_known = 1;
	updater_release_offerable = newer;
	pthread_mutex_unlock(&updater_lock);

	if(!newer) {
		log_info("updater: the client is up to date");
		updater_set_state(UPDATER_UP_TO_DATE, "the client is up to date");
		return;
	}

	log_info("updater: a newer release is available: %s", release.asset_name);
	pthread_mutex_lock(&updater_lock);
	snprintf(updater_current.release, sizeof(updater_current.release), "%s", release.asset_name);
	pthread_mutex_unlock(&updater_lock);
	updater_set_state(UPDATER_AVAILABLE, "a newer version is available");
}

/* ── Installing ────────────────────────────────────────────────────────── */

/* Builds a path out of a directory and a name. Fails when the result does
   not fit: a path that was cut short would point somewhere else, and the
   update would put the wrong file in the wrong place. */
static int updater_join_path(char* out, size_t out_size, const char* directory, const char* name) {
	int length = snprintf(out, out_size, "%s/%s", directory, name);
	if(length < 0 || (size_t) length >= out_size)
		return -1;
	return 0;
}

/* Builds a path by adding a suffix to a whole path. */
static int updater_path_with_suffix(char* out, size_t out_size, const char* path, const char* suffix) {
	int length = snprintf(out, out_size, "%s%s", path, suffix);
	if(length < 0 || (size_t) length >= out_size)
		return -1;
	return 0;
}

static int updater_copy_file(const char* source, const char* destination) {
	FILE* input = fopen(source, "rb");
	if(!input)
		return -1;
	FILE* output = fopen(destination, "wb");
	if(!output) {
		fclose(input);
		return -1;
	}

	char buffer[65536];
	int result = 0;
	while(1) {
		size_t read = fread(buffer, 1, sizeof(buffer), input);
		if(read > 0 && fwrite(buffer, 1, read, output) != read) {
			result = -1;
			break;
		}
		if(read < sizeof(buffer)) {
			if(ferror(input))
				result = -1;
			break;
		}
	}

	fclose(input);
	if(fclose(output) != 0)
		result = -1;
	return result;
}

#ifndef _WIN32
/* Copies a file by writing a temporary file and renaming it over the
   destination. rename() replaces the destination even when it is being
   executed, which is what makes replacing the running client possible. */
static int updater_replace_file(const char* source, const char* destination) {
	char temporary[1024];
	if(updater_path_with_suffix(temporary, sizeof(temporary), destination, ".new") != 0)
		return -1;
	if(updater_copy_file(source, temporary) != 0) {
		remove(temporary);
		return -1;
	}
	if(rename(temporary, destination) != 0) {
		remove(temporary);
		return -1;
	}

	/* Keep the permissions of the file that is being replaced. */
	struct stat info;
	if(stat(source, &info) == 0)
		chmod(destination, info.st_mode & 07777);
	return 0;
}
#endif

static void updater_make_directory(const char* path) {
#ifdef _WIN32
	_mkdir(path);
#else
	mkdir(path, 0755);
#endif
}

/* Creates a directory and every directory above it. The game's own
   helpers only make one level at a time, but the staging area lives two
   levels down ("cache/update"). */
static int updater_make_directory_tree(const char* path) {
	if(!path || !*path)
		return -1;

	char buffer[512];
	size_t length = strlen(path);
	if(length >= sizeof(buffer))
		return -1;
	memcpy(buffer, path, length + 1);

	for(size_t i = 1; i < length; i++) {
		if(buffer[i] != '/' && buffer[i] != '\\')
			continue;
		char saved = buffer[i];
		buffer[i] = 0;
		updater_make_directory(buffer);
		buffer[i] = saved;
	}

	/* The last component has no slash behind it, so the loop above
	   never reached it. */
	updater_make_directory(buffer);

	if(!file_dir_exists(buffer))
		return -1;
	return 0;
}

static int updater_remove_tree(const char* path);

/* Suffix of the copy of a replaced file kept for rollback. Distinct from
   ".old" (the renamed Windows client) so the two never collide. */
#define UPDATER_BACKUP_SUFFIX ".prev"

/* Copies a directory tree over another one. With backup != 0 every file that
   is replaced keeps a "<name>.prev" copy next to it until the caller either
   discards it (updater_backups_discard) or restores it
   (updater_backups_restore), so a failure part way through a mixed copy does
   not leave a broken installation behind. */
static int updater_copy_tree(const char* source, const char* destination, int backup) {
#ifdef _WIN32
	char pattern[1024];
	snprintf(pattern, sizeof(pattern), "%s/*", source);
	WIN32_FIND_DATAA data;
	HANDLE handle = FindFirstFileA(pattern, &data);
	if(handle == INVALID_HANDLE_VALUE)
		return -1;

	int result = 0;
	do {
		if(!strcmp(data.cFileName, ".") || !strcmp(data.cFileName, ".."))
			continue;
		char from[1024];
		char to[1024];
		if(updater_join_path(from, sizeof(from), source, data.cFileName) != 0 || updater_join_path(to, sizeof(to), destination, data.cFileName) != 0) {
			result = -1;
			continue;
		}
		if(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
			updater_make_directory(to);
			if(updater_copy_tree(from, to, backup) != 0)
				result = -1;
		} else {
			/* A file that is in use cannot be overwritten, but it can
			   be renamed out of the way. */
			char previous[1024];
			if(updater_path_with_suffix(previous, sizeof(previous), to, UPDATER_BACKUP_SUFFIX) != 0) {
				result = -1;
				continue;
			}
			int had_previous = GetFileAttributesA(to) != INVALID_FILE_ATTRIBUTES;
			if(had_previous && !MoveFileExA(to, previous, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
				had_previous = 0;
			if(updater_copy_file(from, to) != 0) {
				/* Restore the file we moved aside if the copy failed. */
				if(had_previous && GetFileAttributesA(previous) != INVALID_FILE_ATTRIBUTES)
					MoveFileExA(previous, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
				result = -1;
			} else if(had_previous && !backup) {
				/* The old file is not needed any more. A file the
				   running client still has open cannot be deleted,
				   and it is replaced by the next update. */
				DeleteFileA(previous);
			}
		}
	} while(FindNextFileA(handle, &data));
	FindClose(handle);
	return result;
#else
	DIR* directory = opendir(source);
	if(!directory)
		return -1;

	int result = 0;
	struct dirent* entry;
	while((entry = readdir(directory)) != NULL) {
		if(!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
			continue;
		char from[1024];
		char to[1024];
		if(updater_join_path(from, sizeof(from), source, entry->d_name) != 0 || updater_join_path(to, sizeof(to), destination, entry->d_name) != 0) {
			result = -1;
			continue;
		}

		struct stat info;
		if(lstat(from, &info) != 0)
			continue;

		if(S_ISLNK(info.st_mode)) {
			char target[1024];
			ssize_t length = readlink(from, target, sizeof(target) - 1);
			if(length < 0)
				continue;
			target[length] = 0;
			if(backup) {
				char previous[1024];
				if(updater_path_with_suffix(previous, sizeof(previous), to, UPDATER_BACKUP_SUFFIX) == 0) {
					struct stat existing;
					if(lstat(to, &existing) == 0 && !S_ISDIR(existing.st_mode)) {
						remove(previous);
						rename(to, previous);
					}
				}
			}
			struct stat existing_target;
			if(lstat(to, &existing_target) == 0 && S_ISDIR(existing_target.st_mode))
				updater_remove_tree(to);
			else
				remove(to);
			if(symlink(target, to) != 0)
				result = -1;
		} else if(S_ISDIR(info.st_mode)) {
			updater_make_directory(to);
			if(updater_copy_tree(from, to, backup) != 0)
				result = -1;
		} else if(S_ISREG(info.st_mode)) {
			if(backup) {
				char previous[1024];
				if(updater_path_with_suffix(previous, sizeof(previous), to, UPDATER_BACKUP_SUFFIX) != 0) {
					result = -1;
					continue;
				}
				struct stat existing;
				if(lstat(to, &existing) == 0 && S_ISREG(existing.st_mode)) {
					if(updater_copy_file(to, previous) != 0) {
						result = -1;
						continue;
					}
				}
			}
			/* The replacement is atomic on POSIX, so the destination is
			   still the old file when this fails. */
			if(updater_replace_file(from, to) != 0)
				result = -1;
		}
	}
	closedir(directory);
	return result;
#endif
}

/* Walks the staged tree and calls visit() with the matching install path of
   every regular file, so the helpers below only ever touch files the update
   itself placed in the installation. */
typedef void (*updater_visit_fn)(void* user, const char* destination);

static void updater_walk_staged(const char* source, const char* destination, updater_visit_fn visit, void* user) {
#ifdef _WIN32
	char pattern[1024];
	snprintf(pattern, sizeof(pattern), "%s/*", source);
	WIN32_FIND_DATAA data;
	HANDLE handle = FindFirstFileA(pattern, &data);
	if(handle == INVALID_HANDLE_VALUE)
		return;
	do {
		if(!strcmp(data.cFileName, ".") || !strcmp(data.cFileName, ".."))
			continue;
		char from[1024];
		char to[1024];
		if(updater_join_path(from, sizeof(from), source, data.cFileName) != 0 || updater_join_path(to, sizeof(to), destination, data.cFileName) != 0)
			continue;
		if(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			updater_walk_staged(from, to, visit, user);
		else
			visit(user, to);
	} while(FindNextFileA(handle, &data));
	FindClose(handle);
#else
	DIR* directory = opendir(source);
	if(!directory)
		return;
	struct dirent* entry;
	while((entry = readdir(directory)) != NULL) {
		if(!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
			continue;
		char from[1024];
		char to[1024];
		if(updater_join_path(from, sizeof(from), source, entry->d_name) != 0 || updater_join_path(to, sizeof(to), destination, entry->d_name) != 0)
			continue;
		struct stat info;
		if(lstat(from, &info) != 0)
			continue;
		if(S_ISDIR(info.st_mode))
			updater_walk_staged(from, to, visit, user);
		else
			visit(user, to);
	}
	closedir(directory);
#endif
}

static void updater_backup_discard_visit(void* user, const char* destination) {
	(void) user;
	char previous[1024];
	if(updater_path_with_suffix(previous, sizeof(previous), destination, UPDATER_BACKUP_SUFFIX) == 0)
		remove(previous);
}

static void updater_backup_restore_visit(void* user, const char* destination) {
	(void) user;
	char previous[1024];
	if(updater_path_with_suffix(previous, sizeof(previous), destination, UPDATER_BACKUP_SUFFIX) != 0)
		return;
	/* Only a file that really has a rollback copy was replaced. A file the
	   failed copy never reached still holds the old version and must be left
	   exactly as it is. */
#ifdef _WIN32
	if(GetFileAttributesA(previous) != INVALID_FILE_ATTRIBUTES)
		MoveFileExA(previous, destination, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
	struct stat rollback;
	if(lstat(previous, &rollback) != 0)
		return;
	remove(destination);
	rename(previous, destination);
#endif
}

/* Deletes the rollback copies of a finished install. A file that cannot be
   removed now (Windows still holds the old client) is simply left for the
   next update. */
static void updater_backups_discard(const char* staged, const char* install_dir) {
	updater_walk_staged(staged, install_dir, updater_backup_discard_visit, NULL);
}

/* Puts every rollback copy back over the file that replaced it. */
static void updater_backups_restore(const char* staged, const char* install_dir) {
	updater_walk_staged(staged, install_dir, updater_backup_restore_visit, NULL);
}

/* Removes files that the new build no longer ships from one asset directory,
   so a renamed resource or library cannot linger next to its replacement.
   Only the directories named here are pruned: the installation directory also
   holds the player's own data (config.ini, logs, demos, videos, cache), which
   must never be touched. */
static void updater_prune_unused(const char* staged, const char* install_dir, const char* relative) {
	char staged_dir[1024];
	char installed_dir[1024];
	if(updater_join_path(staged_dir, sizeof(staged_dir), staged, relative) != 0
	   || updater_join_path(installed_dir, sizeof(installed_dir), install_dir, relative) != 0)
		return;
	/* Only prune a directory the new build still ships. A release that drops
	   the whole folder must not make the update delete it from the install. */
	if(!file_dir_exists(staged_dir) || !file_dir_exists(installed_dir))
		return;

#ifdef _WIN32
	char pattern[1024];
	snprintf(pattern, sizeof(pattern), "%s/*", installed_dir);
	WIN32_FIND_DATAA data;
	HANDLE handle = FindFirstFileA(pattern, &data);
	if(handle == INVALID_HANDLE_VALUE)
		return;
	do {
		if(!strcmp(data.cFileName, ".") || !strcmp(data.cFileName, ".."))
			continue;
		char staged_path[1024];
		char installed_path[1024];
		if(updater_join_path(staged_path, sizeof(staged_path), staged_dir, data.cFileName) != 0
		   || updater_join_path(installed_path, sizeof(installed_path), installed_dir, data.cFileName) != 0)
			continue;
		if(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
			char child_relative[1024];
			int length = snprintf(child_relative, sizeof(child_relative), "%s/%s", relative, data.cFileName);
			if(length > 0 && (size_t) length < sizeof(child_relative))
				updater_prune_unused(staged, install_dir, child_relative);
		} else if(GetFileAttributesA(staged_path) == INVALID_FILE_ATTRIBUTES) {
			SetFileAttributesA(installed_path, FILE_ATTRIBUTE_NORMAL);
			DeleteFileA(installed_path);
		}
	} while(FindNextFileA(handle, &data));
	FindClose(handle);
#else
	DIR* directory = opendir(installed_dir);
	if(!directory)
		return;
	struct dirent* entry;
	while((entry = readdir(directory)) != NULL) {
		if(!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
			continue;
		char staged_path[1024];
		char installed_path[1024];
		if(updater_join_path(staged_path, sizeof(staged_path), staged_dir, entry->d_name) != 0
		   || updater_join_path(installed_path, sizeof(installed_path), installed_dir, entry->d_name) != 0)
			continue;
		struct stat installed_info;
		if(lstat(installed_path, &installed_info) != 0)
			continue;
		if(S_ISDIR(installed_info.st_mode)) {
			char child_relative[1024];
			int length = snprintf(child_relative, sizeof(child_relative), "%s/%s", relative, entry->d_name);
			if(length > 0 && (size_t) length < sizeof(child_relative))
				updater_prune_unused(staged, install_dir, child_relative);
		} else if(lstat(staged_path, &installed_info) != 0) {
			remove(installed_path);
		}
	}
	closedir(directory);
#endif
}

/* The path of the running client. */
static int updater_executable_path(char* out, size_t out_size) {
#ifdef _WIN32
	DWORD length = GetModuleFileNameA(NULL, out, (DWORD) out_size);
	if(length == 0 || length >= out_size)
		return -1;
	return 0;
#elif defined(OS_APPLE)
	uint32_t size = (uint32_t) out_size;
	if(_NSGetExecutablePath(out, &size) != 0)
		return -1;
	return 0;
#else
	ssize_t length = readlink("/proc/self/exe", out, out_size - 1);
	if(length < 0)
		return -1;
	/* The path was cut short: the real path is longer, and a path that
	   was cut short points somewhere else. */
	if((size_t) length >= out_size - 1)
		return -1;
	out[length] = 0;

	/* Once the running program has been replaced, the system reports
	   its path as "<path> (deleted)". The name with that suffix does
	   not exist any more and cannot be started.

	   A program whose own name ends in that text is reported with it
	   as well. So the suffix is only removed when the name without it
	   really is the file that is running. */
	const char deleted[] = " (deleted)";
	size_t path_length = strlen(out);
	size_t deleted_length = sizeof(deleted) - 1;
	if(path_length > deleted_length && !strcmp(out + path_length - deleted_length, deleted)) {
		out[path_length - deleted_length] = 0;
		/* When the name without the suffix exists, that is the
		   program that is running. When it does not, the suffix was
		   part of the name, and the name with it is the right one --
		   but it cannot be started, so the update has to say so. */
		if(file_exists(out))
			return 0;
		return -1;
	}
	return 0;
#endif
}

/* Turns a path that may be relative into an absolute one. */
static int updater_absolute_path(const char* path, char* out, size_t out_size) {
	if(!path || !out || out_size == 0)
		return -1;
	if(path[0] == '/') {
		snprintf(out, out_size, "%s", path);
		return 0;
	}

	char working_directory[1024];
	if(!getcwd(working_directory, sizeof(working_directory)))
		return -1;
	int length = snprintf(out, out_size, "%s/%s", working_directory, path);
	if(length < 0 || (size_t) length >= out_size)
		return -1;
	return 0;
}

/* The directory that holds the running client. */
static int updater_install_directory(char* out, size_t out_size) {
	char executable[1024];
	if(updater_executable_path(executable, sizeof(executable)) != 0)
		return -1;
	char* slash = strrchr(executable, '/');
#ifdef _WIN32
	char* backslash = strrchr(executable, '\\');
	if(backslash && (!slash || backslash > slash))
		slash = backslash;
#endif
	if(!slash)
		return -1;
	*slash = 0;
	snprintf(out, out_size, "%s", executable);
	return 0;
}

/* Finds what the archive unpacked into: a "KyroSpades" directory on
   Windows and Linux, a "KyroSpades.app" bundle on macOS. */
static int updater_staged_root(const char* staging, char* out, size_t out_size) {
	char candidate[1024];
	snprintf(candidate, sizeof(candidate), "%s/KyroSpades", staging);
#ifdef _WIN32
	DWORD attributes = GetFileAttributesA(candidate);
	if(attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
#else
	struct stat info;
	if(stat(candidate, &info) == 0 && S_ISDIR(info.st_mode)) {
#endif
		snprintf(out, out_size, "%s", candidate);
		return 0;
	}

	snprintf(candidate, sizeof(candidate), "%s/KyroSpades.app", staging);
#ifdef _WIN32
	attributes = GetFileAttributesA(candidate);
	if(attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
#else
	if(stat(candidate, &info) == 0 && S_ISDIR(info.st_mode)) {
#endif
		snprintf(out, out_size, "%s", candidate);
		return 0;
	}

	return -1;
}

/* Removes a directory tree. Reports whether it really went away: a file
   that was left behind would be copied over the installation, and the
   game would end up with a mixture of two versions.

   A path that does not exist has already gone away. The staging area is
   created by the unpacking that follows, so on a first install it is not
   there yet -- and that is not a failure. */
static int updater_remove_tree(const char* path) {
	if(!file_dir_exists(path))
		return 0;

	int result = 0;
#ifdef _WIN32
	char pattern[1024];
	snprintf(pattern, sizeof(pattern), "%s/*", path);
	WIN32_FIND_DATAA data;
	HANDLE handle = FindFirstFileA(pattern, &data);
	if(handle != INVALID_HANDLE_VALUE) {
		do {
			if(!strcmp(data.cFileName, ".") || !strcmp(data.cFileName, ".."))
				continue;
			char child[1024];
			if(updater_join_path(child, sizeof(child), path, data.cFileName) != 0) {
				result = -1;
				continue;
			}
			if(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
				if(updater_remove_tree(child) != 0)
					result = -1;
				if(!RemoveDirectoryA(child))
					result = -1;
			} else {
				SetFileAttributesA(child, FILE_ATTRIBUTE_NORMAL);
				if(!DeleteFileA(child))
					result = -1;
			}
		} while(FindNextFileA(handle, &data));
		FindClose(handle);
	}
	if(!RemoveDirectoryA(path))
		result = -1;
#else
	DIR* directory = opendir(path);
	if(directory) {
		struct dirent* entry;
		while((entry = readdir(directory)) != NULL) {
			if(!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
				continue;
			char child[1024];
			if(updater_join_path(child, sizeof(child), path, entry->d_name) != 0) {
				result = -1;
				continue;
			}
			struct stat info;
			if(lstat(child, &info) != 0) {
				result = -1;
				continue;
			}
			if(S_ISDIR(info.st_mode)) {
				if(updater_remove_tree(child) != 0)
					result = -1;
			} else if(remove(child) != 0) {
				result = -1;
			}
		}
		closedir(directory);
	}
	if(rmdir(path) != 0)
		result = -1;
#endif
	return result;
}

/* ── Windows ───────────────────────────────────────────────────────────── */

#ifdef _WIN32
static int updater_install_windows(const char* staged, char* err, size_t err_size) {
	char install_dir[1024];
	if(updater_install_directory(install_dir, sizeof(install_dir)) != 0) {
		snprintf(err, err_size, "could not find the installation directory");
		return -1;
	}

	/* The running executable cannot be overwritten, but it can be
	   renamed, which frees the name for the new one. */
	char running[1024];
	if(updater_join_path(running, sizeof(running), install_dir, "client.exe") != 0) {
		snprintf(err, err_size, "the installation path is too long");
		return -1;
	}
	char backup[1024];
	if(updater_path_with_suffix(backup, sizeof(backup), running, ".old") != 0) {
		snprintf(err, err_size, "the installation path is too long");
		return -1;
	}
	char staged_client[1024];
	if(updater_join_path(staged_client, sizeof(staged_client), staged, "client.exe") != 0
	   || GetFileAttributesA(staged_client) == INVALID_FILE_ATTRIBUTES) {
		snprintf(err, err_size, "the downloaded build has no client executable");
		return -1;
	}
	if(!MoveFileExA(running, backup, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		snprintf(err, err_size, "could not rename the running client");
		return -1;
	}

	if(updater_copy_tree(staged, install_dir, 1) != 0) {
		/* Put every file that was already replaced back before returning. */
		updater_backups_restore(staged, install_dir);
		MoveFileExA(backup, running, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
		snprintf(err, err_size, "could not copy the new build into '%s'", install_dir);
		return -1;
	}

	/* Start the new client before this one exits: it owns the new
	   client.exe, while this process keeps the renamed old one. */
	char command[2048];
	snprintf(command, sizeof(command), "\"%s\" --updated", running);
	STARTUPINFOA startup;
	memset(&startup, 0, sizeof(startup));
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process;
	memset(&process, 0, sizeof(process));
	if(!CreateProcessA(running, command, NULL, NULL, FALSE, 0, NULL, install_dir, &startup, &process)) {
		updater_backups_restore(staged, install_dir);
		MoveFileExA(backup, running, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
		snprintf(err, err_size, "could not start the updated client");
		return -1;
	}
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	/* The new client is running: drop the rollback copies and the assets the
	   new build no longer ships. */
	updater_backups_discard(staged, install_dir);
	updater_prune_unused(staged, install_dir, "resources");
	updater_prune_unused(staged, install_dir, "lib");
	return 0;
}
#endif

/* ── Linux ─────────────────────────────────────────────────────────────── */

#if !defined(_WIN32) && !defined(OS_APPLE)
static int updater_install_linux(const char* staged, char* err, size_t err_size) {
	/* The path of the running client is read before the new files are
	   put in place. Once the running program has been replaced, the
	   system reports its path as "<path> (deleted)", and that name
	   cannot be started any more -- so the name has to be taken while
	   it still exists. */
	char executable[1024];
	if(updater_executable_path(executable, sizeof(executable)) != 0) {
		snprintf(err, err_size, "could not find the running client");
		return -1;
	}

	char install_dir[1024];
	if(updater_install_directory(install_dir, sizeof(install_dir)) != 0) {
		snprintf(err, err_size, "could not find the installation directory");
		return -1;
	}
	if(access(executable, X_OK) != 0) {
		snprintf(err, err_size, "the installed client cannot be executed");
		return -1;
	}
	char staged_client[1024];
	if(updater_join_path(staged_client, sizeof(staged_client), staged, "client") != 0) {
		snprintf(err, err_size, "the downloaded build has no runnable client");
		return -1;
	}
	if(access(staged_client, X_OK) != 0) {
		/* An archive repacked on a host that does not store Unix modes
		   extracts the client without its execute bit; restore it rather
		   than refusing an otherwise valid build. */
		struct stat client_info;
		if(stat(staged_client, &client_info) != 0 || !S_ISREG(client_info.st_mode)
		   || chmod(staged_client, client_info.st_mode | S_IXUSR | S_IXGRP | S_IXOTH) != 0
		   || access(staged_client, X_OK) != 0) {
			snprintf(err, err_size, "the downloaded build has no runnable client");
			return -1;
		}
	}

	if(updater_copy_tree(staged, install_dir, 1) != 0) {
		updater_backups_restore(staged, install_dir);
		snprintf(err, err_size, "could not copy the new build into '%s'", install_dir);
		return -1;
	}

	/* The copy preserves the mode of the file it replaced, which may have
	   lost its execute bit; make sure the client we are about to exec is
	   runnable before the rollback copies go away. */
	{
		struct stat exe_info;
		if(stat(executable, &exe_info) == 0 && !(exe_info.st_mode & 0111))
			chmod(executable, exe_info.st_mode | S_IXUSR | S_IXGRP | S_IXOTH);
		if(access(executable, X_OK) != 0) {
			updater_backups_restore(staged, install_dir);
			snprintf(err, err_size, "the installed client is not executable");
			return -1;
		}
	}

	updater_backups_discard(staged, install_dir);
	updater_prune_unused(staged, install_dir, "resources");
	updater_prune_unused(staged, install_dir, "lib");

	/* The install is done and the loop is about to replace this process, so
	   the unpacked tree is removed here: no code runs after a successful
	   execv. */
	{
		char staging_parent[1024];
		snprintf(staging_parent, sizeof(staging_parent), "%s", staged);
		char* slash = strrchr(staging_parent, '/');
		if(slash) {
			*slash = 0;
			updater_remove_tree(staging_parent);
		}
	}

	/* Replace this process with the new client. The running image stays
	   valid until the last reference to it is gone, so renaming over it
	   works. */
	char* argv[3];
	argv[0] = executable;
	argv[1] = (char*) "--updated";
	argv[2] = NULL;
	execv(executable, argv);

	snprintf(err, err_size, "could not start the updated client");
	return -1;
}
#endif

/* ── macOS ─────────────────────────────────────────────────────────────── */

#ifdef OS_APPLE
/* The bundle that holds the running client. */
static int updater_macos_bundle(char* out, size_t out_size) {
	char executable[1024];
	if(updater_executable_path(executable, sizeof(executable)) != 0)
		return -1;
	char* marker = strstr(executable, ".app/");
	if(!marker)
		return -1;
	size_t length = (size_t) (marker - executable) + 4;
	if(length >= out_size)
		return -1;
	memcpy(out, executable, length);
	out[length] = 0;
	return 0;
}

/* A bundle that is in use cannot be replaced while the game runs: writing
   over the code invalidates the signature macOS checks. The replacement is
   therefore done by a helper that waits for the game to exit.

   The helper is started without a shell command line: the paths are
   handed to it as separate arguments, so a path that contains a quote or
   a dollar sign cannot break the command. */
static int updater_install_macos(const char* staged, char* err, size_t err_size) {
	char bundle[1024];
	if(updater_macos_bundle(bundle, sizeof(bundle)) != 0) {
		snprintf(err, err_size, "could not find the application bundle");
		return -1;
	}

	/* The helper waits for this process to go away, copies the new
	   bundle next to the old one, swaps them, signs the new bundle and
	   starts it. $1 is the bundle, $2 is the staged copy. */
	static const char* script =
		"while kill -0 \"$3\" 2>/dev/null; do sleep 1; done\n"
		"rm -rf \"$1.new\"\n"
		"if /usr/bin/ditto \"$2\" \"$1.new\"; then\n"
		"  rm -rf \"$1.old\"\n"
		"  if mv \"$1\" \"$1.old\" && mv \"$1.new\" \"$1\"; then\n"
		"    /usr/bin/codesign --force --deep --sign - --timestamp=none \"$1\" || true\n"
		"    rm -rf \"$1.old\"\n"
		"  else\n"
		"    [ -e \"$1\" ] || mv \"$1.old\" \"$1\"\n"
		"  fi\n"
		"fi\n"
		"/usr/bin/open \"$1\"\n";

	/* The helper has to survive this process, so it gets its own
	   session and its output is thrown away. Capture the parent PID
	   before forking: the child's own getpid() is the helper's PID, so
	   waiting on it would never end.

	   fork() happens on the updater worker while the render and audio
	   threads run, so everything the child needs is prepared here: the
	   child only calls async-signal-safe functions (setsid, open, dup2,
	   close, execv, _exit) and never malloc/printf/getcwd. */
	long update_parent_pid = (long)getpid();
	char pid_text[32];
	snprintf(pid_text, sizeof(pid_text), "%ld", update_parent_pid);
	/* The staged copy is relative to the working directory, and the
	   helper inherits it, but an absolute path is safer. */
	char staged_absolute[1024];
	const char* staged_argument = staged;
	if(updater_absolute_path(staged, staged_absolute, sizeof(staged_absolute)) == 0)
		staged_argument = staged_absolute;

	pid_t pid = fork();
	if(pid < 0) {
		snprintf(err, err_size, "could not start the update helper");
		return -1;
	}
	if(pid == 0) {
		setsid();

		int null_fd = open("/dev/null", O_RDWR);
		if(null_fd >= 0) {
			dup2(null_fd, STDIN_FILENO);
			dup2(null_fd, STDOUT_FILENO);
			dup2(null_fd, STDERR_FILENO);
			if(null_fd > STDERR_FILENO)
				close(null_fd);
		}

		char* argv[8];
		argv[0] = (char*) "/bin/sh";
		argv[1] = (char*) "-c";
		argv[2] = (char*) script;
		argv[3] = (char*) "kyrospades-updater";
		argv[4] = bundle;
		argv[5] = (char*) staged_argument;
		argv[6] = pid_text;
		argv[7] = NULL;

		execv("/bin/sh", argv);
		_exit(127);
	}

	return 0;
}
#endif

/* ── Android ───────────────────────────────────────────────────────────── */

#ifdef __ANDROID__
static int updater_install_android(const char* archive_path, char* err, size_t err_size) {
	/* The system installer needs the file in a place the FileProvider
	   can hand out, which is the app's external files directory. The
	   client runs with that directory as its working directory.

	   The hand-off can fail -- the file may be gone, or the system may
	   have no installer for it -- so it is checked, otherwise the game
	   would say that the update was installed when nothing happened. */
	if(window_install_apk(archive_path) == 0) {
		snprintf(err, err_size, "the system installer could not be opened");
		return -1;
	}
	return 0;
}
#endif

/* ── Downloading and installing ─────────────────────────────────────────── */

static void updater_download_progress(void* user, size_t transferred, size_t total) {
	(void) user;
	pthread_mutex_lock(&updater_lock);
	updater_current.downloaded = transferred;
	updater_current.total = total;
	updater_current.progress = total > 0 ? (double) transferred / (double) total : 0.0;
	pthread_mutex_unlock(&updater_lock);
}

static void updater_run_update(void) {
	char err[512] = {0};

	pthread_mutex_lock(&updater_lock);
	struct updater_release release = updater_release_info;
	int known = updater_release_known;
	int offerable = updater_release_offerable;
	pthread_mutex_unlock(&updater_lock);

	if(!known || !offerable || !release.download_url[0]) {
		updater_set_state(UPDATER_IDLE, "there is no update to install");
		return;
	}

	if(strncmp(release.download_url, "https://", 8) != 0) {
		updater_set_state(UPDATER_FAILED, "the release download URL is not https, refusing to install it");
		return;
	}

	if(!release.sha256[0]) {
		updater_set_state(UPDATER_FAILED, "the release publishes no checksum, refusing to install it");
		return;
	}

	pthread_mutex_lock(&updater_lock);
	updater_current.downloaded = 0;
	updater_current.total = 0;
	updater_current.progress = 0.0;
	pthread_mutex_unlock(&updater_lock);
	updater_set_state(UPDATER_DOWNLOADING, "downloading the update");

	/* The archive is downloaded next to the other writable game
	   directories. On Android that directory is also the one the system
	   installer can read the file from. */
	if(!release.asset_name[0] || strstr(release.asset_name, "..")
	   || strchr(release.asset_name, '/') || strchr(release.asset_name, '\\')) {
		updater_set_state(UPDATER_FAILED, "the release asset name is invalid");
		return;
	}
	char archive_path[1024];
	int archive_length = snprintf(archive_path, sizeof(archive_path), "%s/%s", UPDATER_STAGING_DIR, release.asset_name);
	if(archive_length < 0 || (size_t)archive_length >= sizeof(archive_path)) {
		updater_set_state(UPDATER_FAILED, "the update download path is too long");
		return;
	}

	/* The staging area does not exist yet on the first run. */
	if(updater_make_directory_tree(UPDATER_STAGING_DIR) != 0) {
		updater_set_state(UPDATER_FAILED, "the update folder could not be created");
		return;
	}

	char user_agent[128];
	httpclient_options opts;
	updater_http_options(&opts, user_agent, sizeof(user_agent));
	opts.want_sha256 = 1;
	opts.progress = updater_download_progress;

	httpclient_response response;
	if(httpclient_download(release.download_url, archive_path, &opts, &response, err, sizeof(err)) != 0) {
		log_warn("updater: the download failed: %s", err);
		updater_set_state(UPDATER_FAILED, err);
		return;
	}

	/* The checksum the release API publishes is the hash of the file
	   itself, so the digest of the download has to match it exactly. */
	if(!updater_equals_ci(response.sha256, release.sha256)) {
		log_warn("updater: the download does not match the published checksum");
		updater_set_state(UPDATER_FAILED, "the download is damaged and was discarded");
		remove(archive_path);
		return;
	}

	if(release.size > 0 && response.content_length > 0 && response.content_length != release.size) {
		updater_set_state(UPDATER_FAILED, "the download has the wrong size and was discarded");
		remove(archive_path);
		return;
	}

	log_info("updater: the download is verified, installing it");
	updater_set_state(UPDATER_INSTALLING, "installing the update");

#ifdef __ANDROID__
	/* The APK is handed to the system installer, which asks the user
	   for permission and replaces the app. */
	if(updater_install_android(archive_path, err, sizeof(err)) != 0) {
		updater_set_state(UPDATER_FAILED, err);
		return;
	}
	/* The release that was handed over is never offered again. It is
	   only remembered now, when it really was: a release that was
	   remembered before the install failed would hide itself, and the
	   update could never be tried again. */
	updater_mark_installed(release.sha256);
	updater_set_state(UPDATER_INSTALLED, "the update was sent to the system installer");
	return;
#else
	/* The desktop builds are archives that have to be unpacked first.
	   The old staging area has to go: a file that was left behind
	   would be unpacked over, and the game would end up with a mixture
	   of two versions. */
	char staging[1024] = {0};
	int staging_ready = 0;
	for(int attempt = 0; attempt < 4; attempt++) {
		if(attempt == 0)
			snprintf(staging, sizeof(staging), "%s/extracted", UPDATER_STAGING_DIR);
		else
			snprintf(staging, sizeof(staging), "%s/extracted-%d", UPDATER_STAGING_DIR, attempt);
		if(updater_remove_tree(staging) == 0) {
			staging_ready = 1;
			break;
		}
	}
	if(!staging_ready) {
		log_warn("updater: the old staging area could not be emptied");
		updater_set_state(UPDATER_FAILED, "the update folder could not be emptied");
		return;
	}
	if(zip_extract(archive_path, staging, err, sizeof(err)) != 0) {
		log_warn("updater: the archive could not be unpacked: %s", err);
		updater_set_state(UPDATER_FAILED, "the downloaded archive could not be unpacked");
		return;
	}

	char staged[1024];
	if(updater_staged_root(staging, staged, sizeof(staged)) != 0) {
		updater_set_state(UPDATER_FAILED, "the downloaded archive has an unexpected layout");
		return;
	}

	/* The archive has been unpacked: it is not needed any more, and on Linux
	   no code runs after the successful execv to remove it later. */
	remove(archive_path);

	int install_result = -1;
#ifdef _WIN32
	install_result = updater_install_windows(staged, err, sizeof(err));
#elif defined(OS_APPLE)
	install_result = updater_install_macos(staged, err, sizeof(err));
#else
	install_result = updater_install_linux(staged, err, sizeof(err));
#endif

	if(install_result != 0) {
		log_warn("updater: the install failed: %s", err);
		updater_set_state(UPDATER_FAILED, err);
		return;
	}

#ifndef OS_APPLE
	/* Windows reaches this point (Linux never returns from its execv, and
	   macOS still needs the staged tree for its helper). Best effort: a
	   leftover file must not turn a successful update into a failure. */
	if(updater_remove_tree(staging) != 0)
		log_warn("updater: the unpacked update could not be removed");
	for(int attempt = 0; attempt < 4; attempt++) {
		char stale[1024];
		if(attempt == 0)
			snprintf(stale, sizeof(stale), "%s/extracted", UPDATER_STAGING_DIR);
		else
			snprintf(stale, sizeof(stale), "%s/extracted-%d", UPDATER_STAGING_DIR, attempt);
		if(strcmp(stale, staging) != 0)
			updater_remove_tree(stale);
	}
#endif

	/* The release that was installed is never offered again. It is only
	   remembered now, when it really was: a release that was remembered
	   before the install failed would hide itself, and the update could
	   never be tried again. */
	updater_mark_installed(release.sha256);
	updater_set_state(UPDATER_INSTALLED, "the update was installed");

#ifdef _WIN32
	/* The new client is already running; this one has nothing left to
	   do. */
	updater_request_exit();
#elif defined(OS_APPLE)
	/* The helper replaces the bundle once this process is gone. */
	updater_request_exit();
#endif
#endif
}

/* ── The worker thread ─────────────────────────────────────────────────── */

/* Short poll so quitting does not wait a whole second for the worker. */
static void updater_sleep_ms(int milliseconds) {
#ifdef _WIN32
	Sleep((DWORD) milliseconds);
#else
	struct timespec delay;
	delay.tv_sec = milliseconds / 1000;
	delay.tv_nsec = (long) (milliseconds % 1000) * 1000000L;
	while(nanosleep(&delay, &delay) != 0 && errno == EINTR) {}
#endif
}

static void* updater_worker(void* argument) {
	(void) argument;
	time_t next_check = 0;

	pthread_mutex_lock(&updater_lock);
	if(updater_delay_first_check)
		next_check = time(NULL) + UPDATER_AFTER_UPDATE_DELAY_SECONDS;
	pthread_mutex_unlock(&updater_lock);

	if(next_check == 0) {
		/* The GitHub API allows 60 unauthenticated requests per hour
		   and address, so every client that starts at the same moment
		   must not ask at the same moment. The first check is spread
		   out over a few minutes. */
#ifdef _WIN32
		unsigned int seed = (unsigned int) _getpid();
#else
		unsigned int seed = (unsigned int) getpid();
#endif
		unsigned int spread = ((unsigned int) time(NULL) ^ seed ^ (unsigned int) (uintptr_t) &updater_thread) % UPDATER_FIRST_CHECK_SPREAD_SECONDS;
		next_check = time(NULL) + (time_t) spread;
	}

	while(1) {
		pthread_mutex_lock(&updater_lock);
		int running = updater_thread_running;
		int check = updater_check_requested;
		int update = updater_update_requested;
		int exit_wanted = updater_exit_wanted;
		updater_check_requested = 0;
		updater_update_requested = 0;
		pthread_mutex_unlock(&updater_lock);

		if(!running)
			break;

		/* The game is closing: nothing more is to be checked or
		   downloaded. */
		if(exit_wanted)
			break;

		if(update) {
			updater_run_update();
			/* The release was just installed, so the next check waits:
			   the published release can look newer than the commit it
			   was built from. */
			next_check = time(NULL) + UPDATER_AFTER_UPDATE_DELAY_SECONDS;
			continue;
		}

		if(check || time(NULL) >= next_check) {
			updater_run_check();
			next_check = time(NULL) + UPDATER_CHECK_INTERVAL_SECONDS;
			continue;
		}

		updater_sleep_ms(250);
	}

	return NULL;
}

void updater_init(void) {
	/* The identity of the running build comes from the compile time
	   defines, so the updater can tell whether the published release is
	   newer than this client. */
	snprintf(updater_local.commit, sizeof(updater_local.commit), "%s", KYROSPADES_COMMIT_SHA);
	updater_local.commit_time = (long) KYROSPADES_COMMIT_TIME;
	updater_local.build_time = (long) KYROSPADES_BUILD_TIME;

	pthread_mutex_lock(&updater_lock);
	if(updater_thread_started) {
		pthread_mutex_unlock(&updater_lock);
		return;
	}
	updater_thread_running = 1;
	pthread_mutex_unlock(&updater_lock);

	if(pthread_create(&updater_thread, NULL, updater_worker, NULL) != 0) {
		log_warn("updater: could not start the update checker");
		return;
	}
	pthread_mutex_lock(&updater_lock);
	updater_thread_started = 1;
	pthread_mutex_unlock(&updater_lock);
	log_info("updater: the update checker is running");
}

void updater_deinit(void) {
	pthread_mutex_lock(&updater_lock);
	if(!updater_thread_started) {
		pthread_mutex_unlock(&updater_lock);
		return;
	}
	updater_thread_running = 0;
	updater_thread_started = 0;
	pthread_mutex_unlock(&updater_lock);
	pthread_join(updater_thread, NULL);
}

void updater_request_check(void) {
	pthread_mutex_lock(&updater_lock);
	updater_check_requested = 1;
	pthread_mutex_unlock(&updater_lock);
}

void updater_request_update(void) {
	pthread_mutex_lock(&updater_lock);
	if(updater_current.has_update && updater_current.state != UPDATER_DOWNLOADING && updater_current.state != UPDATER_INSTALLING)
		updater_update_requested = 1;
	pthread_mutex_unlock(&updater_lock);
}

void updater_get_status(updater_status* status) {
	if(!status)
		return;
	pthread_mutex_lock(&updater_lock);
	*status = updater_current;
	pthread_mutex_unlock(&updater_lock);
}

/* Called from main() when the client was just started by the updater. */
void updater_delay_check_after_update(void) {
	pthread_mutex_lock(&updater_lock);
	updater_delay_first_check = 1;
	pthread_mutex_unlock(&updater_lock);
}

void updater_request_exit(void) {
	pthread_mutex_lock(&updater_lock);
	updater_exit_wanted = 1;
	pthread_mutex_unlock(&updater_lock);
}

int updater_exit_requested(void) {
	pthread_mutex_lock(&updater_lock);
	int wanted = updater_exit_wanted;
	pthread_mutex_unlock(&updater_lock);
	return wanted;
}
