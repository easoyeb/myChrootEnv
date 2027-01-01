/* tinyasr native CLI — links the built C API (libtinyasr.a).
 * usage: cli <model.tzf> <vad.onnx> [lid.bin] <lang|auto> <audio.wav> [threads]
 * prints word events (JSON arrays), timing to stderr.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "tinyasr.h"
#include "tinylid.h"

static double now_s(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec / 1e9; }
static void die(const char *m) { fprintf(stderr, "cli: %s\n", m); exit(1); }

int main(int argc, char **argv) {
  if (argc < 5) { fprintf(stderr, "usage: %s model.tzf vad.onnx [lid.bin] <lang|auto> audio.wav [threads]\n", argv[0]); return 2; }
  const char *mp = argv[1], *vp = argv[2], *lidp = NULL, *lang, *wavp; int threads = 1;
  if (argc >= 7) { lidp = argv[3]; lang = argv[4]; wavp = argv[5]; threads = atoi(argv[6]); }
  else if (argc == 6) {
    /* could be: model vad lid lang wav   OR   model vad lang wav threads */
    if (!strcmp(argv[3], "auto") || !strcmp(argv[3], "en") || !strcmp(argv[3], "ru") || !strcmp(argv[3], "uk")) {
      lang = argv[3]; wavp = argv[4];
      if (argv[5][0] >= '0' && argv[5][0] <= '9') threads = atoi(argv[5]);
    } else { lidp = argv[3]; lang = argv[4]; wavp = argv[5]; }
  } else { lang = argv[3]; wavp = argv[4]; }

  char err[512];
  tinyasr_models *m = tinyasr_load_file(mp, vp, err, sizeof err);
  if (!m) { fprintf(stderr, "load: %s\n", err); return 1; }
  if (threads > 0) tinyasr_set_threads(m, (uint32_t)threads);
  { const char *pp = "/root/tinyasr/tinypar.tpar"; char pe[256];
    if (tinyasr_set_para_file(m, pp, pe, sizeof pe)) {} }
  uint32_t nl = tinyasr_lang_count(m);
  fprintf(stderr, "version %u, langs:", tinyasr_version());
  for (uint32_t i = 0; i < nl; i++) fprintf(stderr, " %s", tinyasr_lang(m, i));
  fprintf(stderr, " (threads=%d)\n", threads);

  /* load wav (16-bit PCM, 16k mono/stereo) */
  FILE *f = fopen(wavp, "rb"); if (!f) die("open wav");
  fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  uint8_t *b = malloc(n); if (fread(b, 1, n, f) != (size_t)n) die("read wav"); fclose(f);
  int fmt = 0, bits = 0, ch = 0, rate = 0; uint8_t *data = NULL; size_t dlen = 0;
  for (size_t i = 12; i + 8 <= (size_t)n;) {
    uint32_t len = *(uint32_t *)(b + i + 4);
    if (!memcmp(b + i, "fmt ", 4)) { fmt = *(uint16_t *)(b + i + 8); ch = *(uint16_t *)(b + i + 10); rate = *(uint32_t *)(b + i + 12); bits = *(uint16_t *)(b + i + 22); }
    else if (!memcmp(b + i, "data", 4)) { data = b + i + 8; dlen = len; if (dlen > (size_t)n - (i + 8)) dlen = (size_t)n - (i + 8); break; }
    i += 8 + len + (len & 1);
  }
  if (!data || fmt != 1 || bits != 16 || rate != 16000) { fprintf(stderr, "need 16-bit PCM 16 kHz wav (fmt=%d bits=%d rate=%d)\n", fmt, bits, rate); return 1; }
  size_t ns = dlen / (2 * ch);
  float *pcm = malloc(ns * sizeof(float));
  int16_t *d = (int16_t *)data;
  for (size_t i = 0; i < ns; i++) { int32_t acc = 0; for (int c = 0; c < ch; c++) acc += d[i * ch + c]; pcm[i] = (acc / ch) / 32768.0f; }
  free(b);

  char langbuf[32]; strncpy(langbuf, lang, 31); langbuf[31] = 0;
  if (!strcmp(lang, "auto") && lidp) {
    FILE *lf = fopen(lidp, "rb");
    if (lf) {
      fseek(lf, 0, SEEK_END); long ll = ftell(lf); fseek(lf, 0, SEEK_SET);
      uint8_t *lb = malloc(ll);
      if (fread(lb, 1, ll, lf) == (size_t)ll) {
        TinylidModel *lid = tinylid_load(lb, ll);
        if (lid) {
          char lo[32]; float pr = 0;
          /* restrict to the model's languages */
          char cand[256] = ""; size_t cn = 0;
          for (uint32_t i = 0; i < nl; i++) {
            const char *lc = tinyasr_lang(m, i);
            size_t ll2 = strlen(lc);
            if (cn + ll2 + 2 < sizeof cand) { if (cn) cand[cn++] = ','; memcpy(cand + cn, lc, ll2); cn += ll2; cand[cn] = 0; }
          }
          int r = tinylid_detect(lid, pcm, ns, cand, lo, sizeof lo, &pr);
          if (r == 1) { strncpy(langbuf, lo, 31); fprintf(stderr, "tinylid: %s (p=%.3f)\n", lo, pr); }
          else fprintf(stderr, "tinylid: code %d\n", r);
          tinylid_free(lid);
        }
      }
      free(lb); fclose(lf);
    }
  }
  double t0 = now_s();
  tinyasr_file *fa = tinyasr_file_new(m, langbuf, 0, err, sizeof err);
  if (!fa) { fprintf(stderr, "file_new: %s\n", err); return 1; }
  for (size_t off = 0; off < ns; off += 80000) {
    size_t c = ns - off < 80000 ? ns - off : 80000;
    tinyasr_file_push(fa, pcm + off, c);
    for (const char *r; (r = tinyasr_file_next(fa));) { puts(r); fflush(stdout); }
  }
  tinyasr_file_finish(fa);
  for (const char *r; (r = tinyasr_file_next(fa));) { puts(r); fflush(stdout); }
  double t1 = now_s();
  fprintf(stderr, "audio %.2fs, decode %.2fs (%.1fx realtime)\n", ns / 16000.0, t1 - t0, (ns / 16000.0) / (t1 - t0));
  tinyasr_file_free(fa); tinyasr_free(m);
  return 0;
}
