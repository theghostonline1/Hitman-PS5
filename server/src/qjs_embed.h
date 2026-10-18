// Shared type for the embedded JS table (tools/embed_js.py output + qjs_host.c).
#pragma once
typedef struct { const char *name; const char *src; } embedded_js;
extern const embedded_js EMBEDDED_JS[];

// Data files written to the data directory at startup (tools/embed_files.py).
typedef struct { const char *path; const unsigned char *start, *end; } embedded_file;
extern const embedded_file EMBEDDED_FILES[];
extern const char EMBEDDED_FILES_ID[];
