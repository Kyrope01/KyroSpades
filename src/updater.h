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

#ifndef UPDATER_H
#define UPDATER_H

#include <stddef.h>

/* The in-game updater.

   The client checks the GitHub release of this repository in the background
   and offers an "update" button on the home screen when the published
   release is newer than the running build. Clicking it downloads the
   platform archive, verifies it against the SHA-256 digest the release
   API publishes, unpacks it and puts it in place.

   The release uses a rolling tag, so the tag itself says nothing about
   which build was published. The identity of the published build is taken
   from the workflow run that produced it, and the commit of the running
   build is compared against it. */

/* Where the updater currently is. */
typedef enum {
	UPDATER_IDLE,      /* nothing has been checked yet */
	UPDATER_CHECKING,  /* a check is running */
	UPDATER_UP_TO_DATE,
	UPDATER_AVAILABLE, /* a newer release was found */
	UPDATER_DOWNLOADING,
	UPDATER_INSTALLING,
	UPDATER_INSTALLED, /* the update was applied, a restart is pending */
	UPDATER_FAILED     /* the last attempt failed, `message` says why */
} updater_state;

/* The identity of the running build. */
typedef struct {
	/* The full commit hash, "?" when the build has no git information. */
	char commit[64];
	/* The time the commit was made, 0 when unknown. */
	long commit_time;
	/* The time the build was configured, 0 when unknown. */
	long build_time;
} updater_local_build;

/* The identity of the published build. */
typedef struct {
	/* The commit the published build was made from, empty when unknown. */
	char commit[64];
	/* Whether `commit` is known. */
	int have_commit;
	/* When the release was published. */
	long release_time;
	/* When the published build was made, 0 when unknown. */
	long build_time;
} updater_remote_build;

/* A snapshot of the updater state for the HUD. */
typedef struct {
	updater_state state;
	/* Whether a newer release is available. */
	int has_update;
	/* How far the download got, 0 to 1. */
	double progress;
	size_t downloaded;
	size_t total;
	/* The identity of the published release, for display. */
	char release[128];
	/* The last status message or error. */
	char message[256];
} updater_status;

/* Starts the background checker. Calling it twice is harmless. */
void updater_init(void);

/* Stops the background checker and waits for it to finish. */
void updater_deinit(void);

/* Asks the worker to check for updates now. */
void updater_request_check(void);

/* Asks the worker to download and install the available update. */
void updater_request_update(void);

/* Postpones the first check. The client calls this when it was started by
   the updater, so that it does not immediately offer the update it just
   installed. */
void updater_delay_check_after_update(void);

/* Asks the game to close.

   The worker must never end the game by itself: exit() runs the cleanup
   handlers on the thread that called it, and the worker is not the thread
   that draws the picture. So the worker only asks, and the main loop
   closes the game the normal way. */
void updater_request_exit(void);

/* Whether the updater asked the game to close. */
int updater_exit_requested(void);

/* Copies the current state into `status`. */
void updater_get_status(updater_status* status);

/* The page a user has to visit when the platform cannot install an
   update by itself. */
const char* updater_release_page_url(void);

/* Whether this platform can install an update without help. */
int updater_can_install(void);

/* The platform key used to pick the release asset: "windows", "linux",
   "macos", "android" or "ios". */
const char* updater_platform_key(void);

/* The build identity of the running client. */
const updater_local_build* updater_local_identity(void);

/* Turns a timestamp in the format GitHub uses ("2026-11-29T06:14:21Z")
   into a unix time. Returns 0 when the text cannot be understood. */
long updater_parse_timestamp(const char* text);

/* Whether an asset name belongs to the given platform. The release
   workflow names the archives with spaces while GitHub renames them to
   dots, so the name is matched by pattern and never compared exactly. */
int updater_asset_matches_platform(const char* asset_name, const char* platform);

/* Decides whether the published release is newer than the running build.

   `remote` describes the published build. Its commit is the commit the
   release was built from, and its build time is when that build was made.

   When both commits are known they decide the answer: the release is only
   newer when it was built from a different commit. The timestamps are the
   fallback, and they also keep a build that is newer than the published
   release (a local development build) from being told to update. */
int updater_release_is_newer(const updater_local_build* local, const updater_remote_build* remote);

#endif
