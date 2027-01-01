
/*
    Demo recording and playback for KyroSpades.  See demo.h for the design
    overview.  Recording writes the raw server-to-client packet stream in the
    aos_replay v1 container; playback is adapted from ZeroSpades'
    DemoPlayer / DemoNetClient.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <limits.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <dirent.h>
#endif

#include "demo.h"
#include "damagenumbers.h"
#include "bloodmarks.h"
#include "flashlight_glare.h"
#include "flashlight_ext.h"
#include "vr_presence_ext.h"
#include "file.h"
#include "window.h"
#include "network.h"
#include "daytime_weather.h"
#include "teamplay.h"
#include "smoke_ext.h"
#include "edit_mode.h"
#include "map.h"
#include "player.h"
#include "chunk.h"
#include "log.h"
#include "common.h"


/* ── File listing ─────────────────────────────────────────────────── */

struct demo_list_ctx {
	char*** out;
	int* count;
	int* cap;
};

static void demo_list_cb(const char* name, void* user) {
	struct demo_list_ctx* ctx = user;
	size_t n = strlen(name);
	if (n < 5 || strcmp(name + n - 5, ".demo") != 0)
		return;
	if (*ctx->count == *ctx->cap) {
		int new_cap = *ctx->cap ? *ctx->cap * 2 : 16;
		char** grown = (char**) realloc(*ctx->out, (size_t) new_cap * sizeof(char*));
		if(!grown)
			return; /* keep the list as it is; the caller checks the count */
		*ctx->out = grown;
		*ctx->cap = new_cap;
	}
	char path[512];
	snprintf(path, sizeof(path), "demos/%s", name);
	char* copy = strdup(path);
	if(!copy)
		return;
	(*ctx->out)[(*ctx->count)++] = copy;
}

int demo_list_files(char*** out) {
	const char* dir = "demos";
	*out = NULL;
	int count = 0, cap = 0;

#ifdef _WIN32
	char pattern[256];
	snprintf(pattern, sizeof(pattern), "%s\\*.demo", dir);
	WIN32_FIND_DATAA fd;
	HANDLE h = FindFirstFileA(pattern, &fd);
	if (h == INVALID_HANDLE_VALUE) return 0;
	do {
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
		if (count == cap) {
			cap = cap ? cap * 2 : 16;
			*out = realloc(*out, cap * sizeof(char*));
		}
		char path[512];
		snprintf(path, sizeof(path), "%s/%s", dir, fd.cFileName);
		(*out)[count++] = strdup(path);
	} while (FindNextFileA(h, &fd));
	FindClose(h);
#else
	{
		struct demo_list_ctx ctx = { out, &count, &cap };
		int ret = file_dir_list(dir, demo_list_cb, &ctx);
		if (ret < 0) return 0;
	}
#endif

	if (count > 1) {
		/* simple insertion sort — demo lists are short */
		for (int i = 1; i < count; i++) {
			char* key = (*out)[i];
			int j = i - 1;
			while (j >= 0 && strcmp((*out)[j], key) > 0) {
				(*out)[j + 1] = (*out)[j];
				j--;
			}
			(*out)[j + 1] = key;
		}
	}
	return count;
}

/* ═══════════════════════════════════════════════════════════════════
   Recording
   ═══════════════════════════════════════════════════════════════════ */

struct Demo CurrentDemo;
static const struct Demo ResetStruct;

FILE* create_demo_file(void) {
    char file_name[128];
    char base[96];
    char dir_path[] = "demos";

    /* Keep the explicit cast: an older Beta CI workflow used a broad sed rule
       for mkdir(dir_path, 0755) which also matched the tail of ks_mkdir and
       deleted this second argument on Windows. This spelling is equivalent but
       cannot be corrupted by that legacy substitution. */
    ks_mkdir(dir_path, (int)0755);

    time_t demo_time;
    time(&demo_time);
    struct tm* tm_info = localtime(&demo_time);
    if (tm_info) {
        snprintf(base, sizeof(base), "%s/%04d-%02d-%02d_%02d-%02d-%02d", dir_path,
                 tm_info->tm_year + 1900, tm_info->tm_mon + 1, tm_info->tm_mday,
                 tm_info->tm_hour, tm_info->tm_min, tm_info->tm_sec);
    } else {
        snprintf(base, sizeof(base), "%s/demo-%lld", dir_path, (long long)demo_time);
    }

    /* Two connect attempts in the same second (0.75, then 0.76) would clash
       on the timestamped name; pick the first free variant rather than
       truncating the recording that is already there. */
    int attempt = 0;
    for (;;) {
        if (attempt == 0)
            snprintf(file_name, sizeof(file_name), "%s.demo", base);
        else
            snprintf(file_name, sizeof(file_name), "%s-%d.demo", base, attempt);
        if (!file_exists(file_name)) break;
        if (++attempt > 99) {
            log_error("Demo: no free file name for %s", base);
            return NULL;
        }
    }

    FILE* file = fopen(file_name, "wb");
    if (!file) {
        log_error("Demo failed to create file '%s'", file_name);
        return NULL;
    }

    /* aos_replay header: file version 1; the protocol version byte is a
       placeholder here and is rewritten by demo_set_protocol_version() once
       the connection attempt that produces the packets has succeeded. */
    unsigned char header[2] = { 1, 3 };
    if (fwrite(header, 1, sizeof(header), file) != sizeof(header)) {
        log_error("Demo: could not write the header to '%s'", file_name);
        fclose(file);
        return NULL;
    }
    return file;
}

void register_demo_packet(ENetPacket* packet) {
    if (!CurrentDemo.fp) return;

    if (!packet || !packet->data || !packet->dataLength || packet->dataLength > USHRT_MAX) {
        log_error("Demo: packet cannot be represented in the recording; stopping");
        demo_stop_record();
        return;
    }
    float c_time = (float)(window_time() - CurrentDemo.start_time);
    unsigned short len = (unsigned short)packet->dataLength;
    if (!isfinite(c_time) || c_time < 0 ||
        fwrite(&c_time, sizeof(c_time), 1, CurrentDemo.fp) != 1 ||
        fwrite(&len, sizeof(len), 1, CurrentDemo.fp) != 1 ||
        fwrite(packet->data, 1, len, CurrentDemo.fp) != len) {
        log_error("Demo: recording write failed; stopping");
        demo_stop_record();
    }
}

static void demo_record_teamplay_packet(const uint8_t* data, size_t len) {
    ENetPacket packet = {0};
    packet.data = (enet_uint8*)data;
    packet.dataLength = len;
    register_demo_packet(&packet);
}

/* Set when a recording starts; cleared once the initial state has been
   written or the recording stops. The initial-state packets are deliberately
   NOT written at demo_start_record time: recording begins before the connect
   attempt, before any extension has been negotiated, so they would always
   no-op there. They are written after the first recorded StateData instead,
   when ExtInfo has been processed and the Sky/teamplay state is known. */
static bool g_initial_state_pending = false;

/* Rewrite the protocol-version byte (offset 1) of the recording header.
   Called by the connection code once the version the server actually
   accepted is known (0.75 is tried first, then 0.76), so the file matches
   the bytes inside. */
void demo_set_protocol_version(int version) {
    if (version < 3 || version > 4) return;
    FILE* fp = CurrentDemo.fp;
    if (!fp) return;

    long pos = ftell(fp);
    if (pos < 0) { log_warn("Demo: cannot seek to header"); return; }
    fflush(fp);
    if (fseek(fp, 1, SEEK_SET) != 0) {
        log_warn("Demo: cannot seek to version byte");
        return;
    }
    unsigned char v = (unsigned char)version;
    int ok = fwrite(&v, 1, 1, fp) == 1;
    if (fseek(fp, pos, SEEK_SET) != 0) {
        /* The file is positioned somewhere the recorder did not expect;
           continuing there would corrupt the stream. Stop the recording
           instead of silently writing garbage. */
        log_error("Demo: failed to restore position after header patch; stopping recording");
        demo_stop_record();
        return;
    }
    if (!ok) log_warn("Demo: could not record protocol version in header");
}

/* Write the synthesized initial-state packets (teamplay config and marks,
   day/night Sky) into the active recording. Called by the receive path
   right after the first recorded StateData of a map; a recording started
   before those extensions existed needs the state that was already in
   force. No-op when not recording or already written. */
void demo_record_initial_state(void) {
    if (!g_initial_state_pending || !CurrentDemo.fp) return;
    g_initial_state_pending = false;
    teamplay_record_initial(demo_record_teamplay_packet);
    /* Only valid once the extension negotiated and the Sky is known; the
       recorders no-op otherwise. */
    daytime_weather_record_initial(demo_record_teamplay_packet);
}

void demo_start_record(void) {
    /* Never leak a previous handle: a previous recording must be closed
       before a new one is opened. */
    if (CurrentDemo.fp) demo_stop_record();

    CurrentDemo.fp         = create_demo_file();
    CurrentDemo.start_time = (float)window_time();
    g_initial_state_pending = (CurrentDemo.fp != NULL);
    if (CurrentDemo.fp) log_info("Demo Recording started.");
    else                log_error("Demo Recording could not start");
}

void demo_stop_record(void) {
    bool was_recording = CurrentDemo.fp != NULL;
    g_initial_state_pending = false;
    if (CurrentDemo.fp) fclose(CurrentDemo.fp);
    CurrentDemo = ResetStruct;
    if (was_recording) log_info("Demo Recording ended.");
}

/* ═══════════════════════════════════════════════════════════════════
   Playback  (adapted from ZeroSpades DemoPlayer / DemoNetClient)
   ═══════════════════════════════════════════════════════════════════ */

struct DemoPlayback DemoPlaybackState;

/* Two independent fast-replay behaviours:
   demo_seeking — backward reset-replay only.  The world was restored from
     the saved snapshot, so map packets (MapStart/MapChunk/StateData) must be
     suppressed.  network.c's map handlers test demo_is_seeking().
   demo_muting  — any fast pass (forward OR backward).  Suppresses one-shot
     effects (sounds, particles) so a seek isn't a wall of noise.  Map loads
     and chat are NOT suppressed by this. */
bool        demo_seeking = false;
static bool demo_muting  = false;

/* Convenience: safe cast because packets[] is declared in network.h */
extern void (*packets[256])(void* data, int len);

/* ── Helpers ──────────────────────────────────────────────────────── */

bool demo_is_playing(void)  { return DemoPlaybackState.active; }
bool demo_is_seeking(void)  { return demo_seeking; }
bool demo_mute_effects(void) { return demo_seeking || demo_muting; }

/* ── Game clock ───────────────────────────────────────────────────────
   Monotonic clock that equals window_time() during normal play but STOPS
   advancing while the demo is frozen (paused or finished).

   Invariant: game_time() == window_time() - g_paused_total, where
   g_paused_total is the total wall-clock time spent frozen so far.  While
   frozen we additionally subtract the current freeze interval so the value
   holds still; on unfreeze that interval is folded into g_paused_total, so
   the clock resumes exactly where it stopped.

   game_clock_sync() owns all freeze/unfreeze bookkeeping and is called at
   every state transition (pause/resume/finish/open/close) plus once per
   frame from demo_playback_update().  game_time() is therefore a pure
   getter and cheap to call many times per frame.                          */

static double g_paused_total = 0.0;  /* total seconds spent frozen          */
static double g_freeze_start = 0.0;  /* window_time() when current freeze began */
static bool   g_is_frozen    = false;

bool demo_is_frozen(void) {
	return DemoPlaybackState.active &&
	       (DemoPlaybackState.paused || DemoPlaybackState.finished);
}

/* Call whenever the frozen state may have changed.  Idempotent. */
static void game_clock_sync(void) {
	bool want = demo_is_frozen();
	if (want && !g_is_frozen) {
		g_freeze_start = window_time();
		g_is_frozen = true;
	} else if (!want && g_is_frozen) {
		g_paused_total += window_time() - g_freeze_start;
		g_is_frozen = false;
	}
}

float game_time(void) {
	double t = window_time() - g_paused_total;
	if (g_is_frozen)
		t -= window_time() - g_freeze_start; /* hold still while frozen */
	return (float)t;
}

static void free_packets(void) {
    if (DemoPlaybackState.packets) {
        for (int i = 0; i < DemoPlaybackState.packet_count; i++)
            free(DemoPlaybackState.packets[i].data);
        free(DemoPlaybackState.packets);
        DemoPlaybackState.packets       = NULL;
        DemoPlaybackState.packet_count  = 0;
        DemoPlaybackState.packet_capacity = 0;
    }
    if (DemoPlaybackState.maps) {
        for (int i = 0; i < DemoPlaybackState.map_count; i++)
            free(DemoPlaybackState.maps[i].data);
        free(DemoPlaybackState.maps);
        DemoPlaybackState.maps         = NULL;
        DemoPlaybackState.map_count    = 0;
        DemoPlaybackState.map_capacity = 0;
    }
}

/* Dispatch a single pre-loaded packet through the existing handler table. */
static inline void dispatch_packet(const struct DemoPacketEntry* e) {
    unsigned char id = e->data[0];
    if (packets[id])
        (*packets[id])(e->data + 1, (int)(e->length - 1));
}

/* ── Bootstrap-end detection ─────────────────────────────────────── *
 *  ZeroSpades calls this "bootstrapEndTime".  The recorder writes     *
 *  MapStart / MapChunk / StateData / ExistingPlayer immediately after  *
 *  the stopwatch starts, so they all have very small but positive      *
 *  timestamps.  Seek(0) must not land before them or the world is     *
 *  uninitialised.  We keep the timestamp of the last such packet.     */
static void detect_bootstrap_end(void) {
    DemoPlaybackState.bootstrap_end_time = 0.0f;
    for (int i = 0; i < DemoPlaybackState.packet_count; i++) {
        const struct DemoPacketEntry* e = &DemoPlaybackState.packets[i];
        unsigned char t = e->data[0];
        /* Mid-game Teamplay Config and the initial active-mark snapshot
           precede the map packets. Seek(0) must still reach StateData. */
        bool teamplay_bootstrap = t == TEAMPLAY_PACKET_ID && e->length > 1
                && (e->data[1] == 0 || e->data[1] == 2);
        if (t != PACKET_MAPSTART_ID && t != PACKET_MAPCHUNK_ID &&
            t != PACKET_STATEDATA_ID && t != PACKET_EXISTINGPLAYER_ID &&
            !teamplay_bootstrap)
            break;
        DemoPlaybackState.bootstrap_end_time =
            DemoPlaybackState.packets[i].timestamp;
    }
}

/* ── Open ─────────────────────────────────────────────────────────── */

bool demo_playback_open(const char* filename) {
    demo_playback_close(); /* also resets Teamplay */

    FILE* f = fopen(filename, "rb");
    if (!f) {
        log_error("Demo: cannot open '%s'", filename);
        return false;
    }

    /* 2-byte header */
    unsigned char header[2];
    if (fread(header, 1, 2, f) != 2) {
        log_error("Demo: file too short to have a header");
        fclose(f);
        return false;
    }
    if (header[0] != 1) {
        log_error("Demo: unsupported file version %d (expected 1)", header[0]);
        fclose(f);
        return false;
    }
    int proto = header[1];
    if (proto != 3 && proto != 4) {
        log_error("Demo: unsupported protocol version %d", proto);
        fclose(f);
        return false;
    }

    /* Pre-load all packets into memory so seeking is O(log n). */
    int capacity = 4096;
    struct DemoPacketEntry* pkts =
        malloc((size_t)capacity * sizeof(struct DemoPacketEntry));
    if (!pkts) { fclose(f); return false; }

    int count = 0;
    float last_ts = 0.0f;

    bool invalid = false;
    /* A crash or kill mid-write leaves a partial record at the end. That is
       an expected crash artifact, not a corrupt file: keep every complete
       record and ignore the trailing partial one. */
    bool truncated = false;
    for (;;) {
        float          ts;
        unsigned short len;

        size_t got = fread(&ts, 1, sizeof(ts), f);
        if (!got && feof(f) && !ferror(f)) break;
        if (got != sizeof(ts)) { truncated = true; break; }
        if (fread(&len, 1, sizeof(len), f) != sizeof(len)) { truncated = true; break; }
        if (!len || !isfinite(ts) || ts < 0 || (count && ts < last_ts)) {
            invalid = true;
            break;
        }

        unsigned char* data = malloc(len);
        if (!data) { invalid = true; break; }
        if (fread(data, 1, len, f) != len) { free(data); truncated = true; break; }

        if (count == capacity) {
            if (capacity > INT_MAX / 2 || (size_t)capacity * 2 > SIZE_MAX / sizeof(*pkts)) {
                free(data); invalid = true; break;
            }
            capacity *= 2;
            struct DemoPacketEntry* tmp =
                realloc(pkts, (size_t)capacity * sizeof(struct DemoPacketEntry));
            if (!tmp) { free(data); invalid = true; break; }
            pkts = tmp;
        }

        pkts[count].timestamp = ts;
        pkts[count].length    = len;
        pkts[count].data      = data;
        count++;
        last_ts = ts;
    }
    fclose(f);

    if (invalid || count == 0) {
        log_error("Demo: invalid or empty recording '%s'", filename);
        for (int i = 0; i < count; i++) free(pkts[i].data);
        free(pkts);
        return false;
    }
    if (truncated)
        log_warn("Demo: '%s' ends with an incomplete record (interrupted write); kept %d records (%.1fs)",
                 filename, count, last_ts);

    DemoPlaybackState.packets          = pkts;
    DemoPlaybackState.packet_count     = count;
    DemoPlaybackState.packet_capacity  = capacity;
    DemoPlaybackState.protocol_version = proto;
    DemoPlaybackState.duration         = last_ts;

    detect_bootstrap_end();

    DemoPlaybackState.active               = true;
    DemoPlaybackState.paused               = false;
    DemoPlaybackState.finished             = false;
    DemoPlaybackState.current_time         = 0.0f;
    DemoPlaybackState.speed                = 1.0f;
    DemoPlaybackState.current_packet_index = 0;
    DemoPlaybackState.last_real_time       = window_time();

    /* Signal to the game that we are "connected" and loading a map.
       The packet handlers (MapStart, MapChunk, StateData) will drive
       network_map_transfer and network_logged_in normally. */
    network_connected  = 1;
    network_logged_in  = 0;
    network_map_transfer = 1;

    log_info("Demo: opened '%s'  proto=%d  %.1fs  %d packets",
             filename, proto, last_ts, count);
    return true;
}

/* ── Close ────────────────────────────────────────────────────────── */

void demo_playback_close(void) {
    teamplay_reset_connection();
    edit_mode_reset_connection();
    vr_presence_ext_reset_connection();
    free_packets();
    memset(&DemoPlaybackState, 0, sizeof(DemoPlaybackState));
    demo_seeking = false;
    demo_muting  = false;
    /* Reset the game clock so a demo that ended while frozen doesn't leave a
       permanent offset on game_time() for whatever runs next. */
    g_paused_total = 0.0;
    g_freeze_start = 0.0;
    g_is_frozen    = false;
    network_connected  = 0;
    network_logged_in  = 0;
    network_map_transfer = 0;
}

/* ── Update (called every frame when demo_is_playing()) ──────────── */

void demo_playback_update(void) {
    if (!DemoPlaybackState.active) return;
    game_clock_sync(); /* keep the game clock's freeze bookkeeping current */
    if (DemoPlaybackState.finished) return;

    double now = window_time();
    float teamplay_cursor = DemoPlaybackState.current_time;
    if (!DemoPlaybackState.paused) {
        float dt = (float)(now - DemoPlaybackState.last_real_time);
        DemoPlaybackState.current_time +=
            dt * DemoPlaybackState.speed;
    }
    DemoPlaybackState.last_real_time = now;

    /* Teamplay durations run on demo timestamps, not real frame time. */
    /* Dispatch all packets whose timestamp is <= current_time. */
    while (DemoPlaybackState.current_packet_index <
           DemoPlaybackState.packet_count) {
        struct DemoPacketEntry* e =
            &DemoPlaybackState.packets[DemoPlaybackState.current_packet_index];
        if (e->timestamp > DemoPlaybackState.current_time) break;
        if (e->timestamp > teamplay_cursor) {
            teamplay_tick(e->timestamp - teamplay_cursor);
            teamplay_cursor = e->timestamp;
        }
        dispatch_packet(e);
        DemoPlaybackState.current_packet_index++;
    }
    if (DemoPlaybackState.current_time > teamplay_cursor)
        teamplay_tick(DemoPlaybackState.current_time - teamplay_cursor);

    if (DemoPlaybackState.current_packet_index >=
        DemoPlaybackState.packet_count) {
        DemoPlaybackState.finished = true;
        game_clock_sync(); /* begin freezing the game clock at end-of-demo */
        log_info("Demo: playback finished (%.1fs)", DemoPlaybackState.duration);
    }
}

/* ── Initial-map snapshot ─────────────────────────────────────────── *
 *  Called by read_PacketStateData() after the VXL is decompressed,    *
 *  but only on the first map load (not during seeking).               */
/* ── Map snapshots ────────────────────────────────────────────────── *
 *  Called by read_PacketStateData() after the VXL is decompressed, on    *
 *  every map load (not during seeking).  Each snapshot records the map    *
 *  bytes plus the time and packet index at which it became active, so a   *
 *  backward seek can restore the right map and replay from there.         */
void demo_playback_save_initial_map(const void* data, size_t size) {
    if (!DemoPlaybackState.active || demo_seeking)
        return; /* don't snapshot during backward replay */

    /* Skip a duplicate snapshot for the StateData we're currently dispatching
       (current_packet_index points at it during normal forward play). */
    int pkt = DemoPlaybackState.current_packet_index;
    if (DemoPlaybackState.map_count > 0 &&
        DemoPlaybackState.maps[DemoPlaybackState.map_count - 1].packet_index == pkt)
        return;

    if (DemoPlaybackState.map_count == DemoPlaybackState.map_capacity) {
        int cap = DemoPlaybackState.map_capacity ? DemoPlaybackState.map_capacity * 2 : 4;
        struct DemoMapSnapshot* tmp =
            realloc(DemoPlaybackState.maps, (size_t)cap * sizeof(*tmp));
        if (!tmp) return;
        DemoPlaybackState.maps = tmp;
        DemoPlaybackState.map_capacity = cap;
    }

    void* copy = malloc(size);
    if (!copy) return;
    memcpy(copy, data, size);

    struct DemoMapSnapshot* m = &DemoPlaybackState.maps[DemoPlaybackState.map_count++];
    m->timestamp    = pkt < DemoPlaybackState.packet_count
                          ? DemoPlaybackState.packets[pkt].timestamp
                          : DemoPlaybackState.current_time;
    m->packet_index = pkt;
    m->data         = copy;
    m->size         = size;
    log_info("Demo: saved map snapshot #%d (%zu bytes, t=%.1fs)",
             DemoPlaybackState.map_count - 1, size, m->timestamp);
}

/* Returns the latest snapshot active at or before `time`, or NULL. */
static struct DemoMapSnapshot* demo_map_for_time(float time) {
    struct DemoMapSnapshot* best = NULL;
    for (int i = 0; i < DemoPlaybackState.map_count; i++) {
        if (DemoPlaybackState.maps[i].timestamp <= time)
            best = &DemoPlaybackState.maps[i];
        else
            break;
    }
    /* Fall back to the first map for very early seeks (before its tiny but
       positive StateData timestamp). */
    if (!best && DemoPlaybackState.map_count > 0)
        best = &DemoPlaybackState.maps[0];
    return best;
}

/* ── World reset (for backward seeks) ─────────────────────────────── *
 *  Restores the map and player table to their initial state so that    *
 *  the fast-replay pass builds a consistent world from t=0.           */
/* Restores the map active at `time` and resets the player table.  Returns the
   packet index of that map's StateData, so the caller can replay from there
   instead of from t=0.  Returns 0 if no snapshot exists. */
static int demo_reset_world(float time) {
    struct DemoMapSnapshot* m = demo_map_for_time(time);
    if (!m) return -1;

    if(!map_vxl_load(m->data, m->size)) {
        log_warn("Could not restore the map for the seek");
        return -1;
    }
    chunk_rebuild_all();
    player_init();
    teamplay_reset_connection();
    /* A backward seek skips MapStart, so its resets happen here. */
    flashlight_ext_reset_map();
    flashlight_glare_reset();
    vr_presence_ext_reset_map();
    player_outfit_ext_reset_map();
    smoke_ext_reset_map();
    player_clear_corpses();
    bloodmarks_clear();
    damagenumbers_clear();
    /* The Time is per map, so a seek replays it from the packets. */
    daytime_weather_reset_world();

    /* Wipe chat so the silent replay rebuilds it from scratch instead of
       appending duplicate join/disconnect lines on every backward seek. */
    chat_clear(0);
    chat_clear(1);
    chat_clear(2);

    network_logged_in    = 0;
    network_map_transfer = 0;
    return m->packet_index;
}

/* ── Fast replay (silent pass used by backward seeks) ─────────────── *
 *  Replays all packets from the start up to target_time with           *
 *  demo_seeking=true so that packet handlers suppress sounds,          *
 *  particles, and chat messages (same pattern as ZeroSpades'           *
 *  SilentWorldListener + seekingMode).                                 *
 *                                                                      *
 *  MapStart and MapChunk are skipped because demo_reset_world() has    *
 *  already restored the map from the saved snapshot.                   */
static void demo_fast_replay_to(int from_index, float target_time) {
    demo_seeking = true;
    demo_muting  = true;
    float teamplay_cursor = 0;
    bool map_loading = true; /* snapshot marks precede the first StateData */

    for (int i = from_index; i < DemoPlaybackState.packet_count; i++) {
        struct DemoPacketEntry* e = &DemoPlaybackState.packets[i];
        if (e->timestamp > target_time) break;
        if (e->timestamp > teamplay_cursor) {
            teamplay_tick(e->timestamp - teamplay_cursor);
            smoke_ext_update(e->timestamp - teamplay_cursor);
            teamplay_cursor = e->timestamp;
        }

        /* Skip map-loading packets — map was restored in demo_reset_world() */
        unsigned char id = e->data[0];
        if (id == PACKET_MAPSTART_ID) {
            teamplay_reset_map();
            map_loading = true;
            continue;
        }
        if (id == PACKET_MAPCHUNK_ID) continue;
        if (id == TEAMPLAY_PACKET_ID && map_loading && e->length > 1 && e->data[1] == 2) {
            /* Before StateData a seek has no live map-transfer flag. Keep
               bootstrap/server marks pending just like ordinary playback. */
            teamplay_receive(e->data + 1, e->length - 1, true, true);
            continue;
        }
        if (packets[id])
            (*packets[id])(e->data + 1, (int)(e->length - 1));
        if (id == PACKET_STATEDATA_ID) {
            teamplay_apply_pending();
            map_loading = false;
        }
    }

    if (target_time > teamplay_cursor) {
        teamplay_tick(target_time - teamplay_cursor);
        smoke_ext_update(target_time - teamplay_cursor);
    }
    demo_seeking = false;
    demo_muting  = false;
}

/* ── Seek ─────────────────────────────────────────────────────────── *
 *  Forward seeks replay only the gap (current_time, target] with effects  *
 *  muted — the world is already correct up to current_time, so there is   *
 *  no reset and the chat log is preserved.                                *
 *  Backward seeks rebuild the world from t=0 (clamped to bootstrap_end)   *
 *  and replay up to the target; demo_reset_world() also wipes chat so the *
 *  silent pass rebuilds it without duplicates.                            */
void demo_playback_seek(float time) {
    if (!DemoPlaybackState.active || !isfinite(time)) return;

    if (time < 0.0f) time = 0.0f;
    if (time > DemoPlaybackState.duration) time = DemoPlaybackState.duration;
    /* Playback cannot precede the world bootstrap; keep its clock aligned
       with the replayed packets and their Teamplay expiry timestamps. */
    if (time < DemoPlaybackState.bootstrap_end_time)
        time = DemoPlaybackState.bootstrap_end_time;

    bool backward = time < DemoPlaybackState.current_time;

    if (backward) {
        int from = demo_reset_world(time); /* restores the map active at `time` */
        if(from >= 0)
            demo_fast_replay_to(from, time);
    } else if (!backward) {
        /* Forward: fast-dispatch the in-between packets exactly as
           demo_playback_update would, just with effects muted.  Map packets
           are NOT skipped here — the world is live, so an in-progress load or
           a mid-demo map change must apply normally. */
        demo_muting = true;
        float teamplay_cursor = DemoPlaybackState.current_time;
        while (DemoPlaybackState.current_packet_index <
               DemoPlaybackState.packet_count) {
            struct DemoPacketEntry* e =
                &DemoPlaybackState.packets[DemoPlaybackState.current_packet_index];
            if (e->timestamp > time) break;
            if (e->timestamp > teamplay_cursor) {
                teamplay_tick(e->timestamp - teamplay_cursor);
                smoke_ext_update(e->timestamp - teamplay_cursor);
                teamplay_cursor = e->timestamp;
            }
            dispatch_packet(e);
            DemoPlaybackState.current_packet_index++;
        }
        if (time > teamplay_cursor) {
            teamplay_tick(time - teamplay_cursor);
            smoke_ext_update(time - teamplay_cursor);
        }
        demo_muting = false;
    }

    DemoPlaybackState.current_time = time;
    DemoPlaybackState.finished     = false;

    /* Binary search for the first packet strictly after the target time. */
    int lo = 0, hi = DemoPlaybackState.packet_count;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (DemoPlaybackState.packets[mid].timestamp <= time)
            lo = mid + 1;
        else
            hi = mid;
    }
    DemoPlaybackState.current_packet_index = lo;
    DemoPlaybackState.last_real_time = window_time();
}

void demo_playback_fast_forward(float seconds) {
    demo_playback_seek(DemoPlaybackState.current_time + seconds);
}

void demo_playback_pause(void) {
    if (DemoPlaybackState.active) {
        DemoPlaybackState.paused = true;
        game_clock_sync();
    }
}

void demo_playback_resume(void) {
    if (DemoPlaybackState.active) {
        /* Re-running a finished demo from a pause is not supported; treat
           resume as a no-op once finished so physics stays frozen. */
        if (DemoPlaybackState.finished)
            return;
        DemoPlaybackState.paused        = false;
        DemoPlaybackState.last_real_time = window_time();
        game_clock_sync(); /* fold the paused interval into the clock */
    }
}

void demo_playback_toggle_pause(void) {
    if (DemoPlaybackState.paused) demo_playback_resume();
    else                          demo_playback_pause();
}

void demo_playback_set_speed(float speed) {
    if (!isfinite(speed)) return;
    if (speed < 0.25f) speed = 0.25f;
    if (speed > 8.0f)  speed = 8.0f;
    DemoPlaybackState.speed = speed;
}
