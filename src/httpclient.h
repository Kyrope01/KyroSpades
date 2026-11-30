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

#ifndef HTTPCLIENT_H
#define HTTPCLIENT_H

#include <stddef.h>

/* A blocking HTTP(S) client used by the in-game updater.

   src/http.h is the vendored single-header client the menu screens use for
   their plaintext requests. It cannot do TLS, does not follow redirects and
   always buffers the whole body in memory, which rules it out for talking to
   api.github.com and for pulling down an 80 MB release archive.

   This client speaks TLS through mbedTLS, follows redirects, understands
   Content-Length and chunked framing, and can stream a response straight to
   a file so nothing large is ever held in RAM.

   Every call blocks, so it belongs on a worker thread, not the render
   thread. All I/O has a timeout, so a dead server cannot hang the game. */

typedef struct httpclient_options {
	/* Sent as the User-Agent header. GitHub answers API requests without a
	   User-Agent with 403 Forbidden, so this must not be empty. */
	const char* user_agent;
	/* How many redirects to follow before giving up. Default 5. */
	int max_redirects;
	/* Connect and read/write timeout in milliseconds. Default 15000/30000. */
	int connect_timeout_ms;
	int io_timeout_ms;
	/* Called after every chunk that was written to the sink. `total` is the
	   expected body size when the server announced one, otherwise 0. */
	void (*progress)(void* user, size_t transferred, size_t total);
	void* progress_user;
	/* Asked before every piece of the body is stored. When it returns a
	   non-zero value the transfer is stopped and the call fails. This is
	   how a download that is no longer wanted can be ended. */
	int (*should_abort)(void* user);
	void* abort_user;
	/* Compute the SHA-256 of the body while it is received. */
	int want_sha256;
} httpclient_options;

typedef struct httpclient_response {
	int status_code;
	char content_type[128];
	/* Size the server announced, or -1 when it did not announce one. */
	long long content_length;
	/* Body of a memory request. Owned by the response, NULL for a download. */
	unsigned char* body;
	size_t body_size;
	/* Lowercase hex digest, empty unless want_sha256 was set. */
	char sha256[65];
	/* The URL the body was finally read from, after any redirects. The
	   redirect target of a GitHub asset carries a signed query string
	   that is nearly a kilobyte long, so this is roomy. */
	char final_url[2048];
} httpclient_response;

void httpclient_response_init(httpclient_response* res);
void httpclient_response_free(httpclient_response* res);

/* Fills `opts` with the defaults. Callers only have to set what they care
   about on top of that. */
void httpclient_options_init(httpclient_options* opts);

/* Requests `url` and stores the body in the response. Returns 0 on success
   and a negative value on failure, with a human readable reason in `err`. */
int httpclient_get(const char* url, const httpclient_options* opts, httpclient_response* res, char* err, size_t err_size);

/* Requests `url` and writes the body to `dest_path`. The file is written
   through a temporary name and renamed into place when the transfer
   succeeded, so an interrupted download never leaves a truncated file
   behind. Returns 0 on success and a negative value on failure. */
int httpclient_download(const char* url, const char* dest_path, const httpclient_options* opts, httpclient_response* res, char* err, size_t err_size);

#endif
