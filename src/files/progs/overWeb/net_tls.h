#ifndef OVERWEB_NET_TLS_H
#define OVERWEB_NET_TLS_H

#include <stdint.h>
#include <stddef.h>

typedef struct {
    int  status_code;
    int  is_https;
    char final_url[512];
    char error[128];
    int  body_len;
} http_resp_t;

// Resolve hostname via UDP DNS (8.8.8.8 / 1.1.1.1). Returns 1 on success.
int dns_resolve(const char* host, uint32_t* out_ip);

// Fetch HTTP or HTTPS URL (follows redirects, decodes chunked encoding).
// Returns 0 on success, <0 on error (details in resp->error).
int http_fetch(const char* url, char* out_body, int max_body, http_resp_t* resp,
               void (*status_cb)(const char* msg));

// URL-encode query string into dst
void url_encode(const char* src, char* dst, int max_dst);

// Resolve relative href against base_url
void url_resolve(const char* base_url, const char* href, char* out, int max_out);

#endif
