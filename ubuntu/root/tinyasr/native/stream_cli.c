/* tinyasr native streaming worker — links libtinyasr.a (built from source).
 * Same protocol as the wasm `stream`:
 *   usage: stream_cli <model.tzf> <vad.onnx> [para.tpar] <lang>
 *   stdin:  [u32 LE n_bytes][n_bytes float32 LE mono 16 kHz pcm] ... [u32 LE 0] = finish
 *   stdout: one JSON event-array line per push/finish
 *   stderr: "ready" when the session is created
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "tinyasr.h"

static double now_s(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec / 1e9; }

int main(int argc, char **argv) {
  if (argc < 4) { fprintf(stderr, "usage: %s model.tzf vad.onnx [para.tpar] <lang>\n", argv[0]); return 2; }
  const char *mp = argv[1], *vp = argv[2], *parap = NULL, *lang = NULL;
  if (argc == 4) lang = argv[3];
  else if (argc == 5) { parap = argv[3]; lang = argv[4]; }
  else return 2;

  char err[512];
  tinyasr_models *m = tinyasr_load_file(mp, vp, err, sizeof err);
  if (!m) { fprintf(stderr, "load: %s\n", err); return 1; }
  if (parap) {
    char perr[512];
    if (!tinyasr_set_para_file(m, parap, perr, sizeof perr)) fprintf(stderr, "para: %s\n", perr);
  }
  tinyasr_session *s = tinyasr_session_new(m, lang, now_s, 0, 0, err, sizeof err);
  if (!s) { fprintf(stderr, "session: %s\n", err); return 1; }
  fprintf(stderr, "ready\n"); fflush(stderr);

  for (;;) {
    uint32_t n;
    if (fread(&n, 4, 1, stdin) != 1) break;
    if (n == 0) break;
    float *buf = malloc(n);
    if (fread(buf, 1, n, stdin) != n) { free(buf); break; }
    const char *r = tinyasr_session_push(s, buf, n / 4);
    free(buf);
    fputs(r ? r : "[]", stdout); fputc('\n', stdout); fflush(stdout);
  }
  const char *r = tinyasr_session_finish(s);
  fputs(r ? r : "[]", stdout); fputc('\n', stdout); fflush(stdout);
  tinyasr_session_free(s);
  /* no tinyasr_free while session objects freed: safe to free now */
  tinyasr_free(m);
  return 0;
}
