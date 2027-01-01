/* tinyasr runner: drives tinyasr.wasm (web build, single thread) via wasmtime C API.
 * usage: run model.tzf vad.onnx [para.tpar] [tinylid.bin] <lang|auto> audio.wav
 * Prints word events as JSON lines.
 */
#include <wasmtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

static uint8_t *readf(const char *p, size_t *n) {
  FILE *f = fopen(p, "rb"); if (!f) { perror(p); exit(1); }
  fseek(f, 0, SEEK_END); long l = ftell(f); fseek(f, 0, SEEK_SET);
  uint8_t *b = malloc(l ? l : 1); if (fread(b, 1, l, f) != (size_t)l) { exit(1); }
  fclose(f); *n = l; return b;
}

static double now_s(void) {
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

static wasmtime_context_t *CTX;
static wasmtime_memory_t MEM;

static wasm_trap_t *now_cb(void *env, wasmtime_caller_t *c, const wasmtime_val_t *a, size_t n, wasmtime_val_t *r, size_t nr) {
  (void)env; (void)c; (void)a; (void)n; (void)nr;
  r[0].kind = WASMTIME_F64; r[0].of.f64 = now_s();
  return NULL;
}

static void die_err(wasmtime_error_t *e) {
  wasm_name_t msg; wasmtime_error_message(e, &msg);
  fprintf(stderr, "error: %.*s\n", (int)msg.size, msg.data);
  wasm_byte_vec_delete(&msg);
  exit(1);
}

static wasmtime_instance_t INST;
static wasmtime_func_t getfn(const char *name) {
  wasmtime_extern_t fn;
  if (!wasmtime_instance_export_get(CTX, &INST, name, strlen(name), &fn)) { fprintf(stderr, "missing export %s\n", name); exit(1); }
  return fn.of.func;
}

static int fn_nresults(const char *name) {
  wasmtime_func_t f = getfn(name);
  wasm_functype_t *ft = wasmtime_func_type(CTX, &f);
  const wasm_valtype_vec_t *rs = wasm_functype_results(ft);
  int n = (int)rs->size;
  wasm_functype_delete(ft);
  return n;
}
static uint32_t call_ptr(const char *name, uint32_t *args, size_t n) {
  wasmtime_func_t f = getfn(name);
  wasmtime_val_t av[16];
  for (size_t i = 0; i < n; i++) { av[i].kind = WASMTIME_I32; av[i].of.i32 = (int32_t)args[i]; }
  int nr = fn_nresults(name);
  wasmtime_val_t r; wasm_trap_t *trap = NULL;
  wasmtime_error_t *e = wasmtime_func_call(CTX, &f, av, n, nr ? &r : NULL, nr, &trap);
  if (e) die_err(e);
  if (trap) { fprintf(stderr, "wasm trap in %s\n", name); exit(1); }
  return nr ? (uint32_t)r.of.i32 : 0;
}

static uint32_t A(uint32_t x) { uint32_t a[1] = {x}; return call_ptr("tinyasr_alloc", a, 1); }
static void D(uint32_t p, uint32_t n) { uint32_t a[2] = {p, n}; call_ptr("tinyasr_dealloc", a, 2); }
static uint8_t *M(void) { return wasmtime_memory_data(CTX, &MEM); }

static int16_t *load_wav(const char *p, size_t *nsamp, int *rate) {
  size_t n; uint8_t *b = readf(p, &n);
  if (n < 44 || memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) { fprintf(stderr, "not wav\n"); exit(1); }
  size_t i = 12; int fmt = 0, bits = 0, ch = 0; uint8_t *data = NULL; size_t dlen = 0;
  while (i + 8 <= n) {
    uint32_t len = *(uint32_t *)(b + i + 4);
    if (!memcmp(b + i, "fmt ", 4)) {
      if (i + 24 > n) break;
      fmt = *(uint16_t *)(b + i + 8); ch = *(uint16_t *)(b + i + 10);
      *rate = *(uint32_t *)(b + i + 12); bits = *(uint16_t *)(b + i + 22);
    } else if (!memcmp(b + i, "data", 4)) {
      data = b + i + 8; dlen = len; if (dlen > n - (i + 8)) dlen = n - (i + 8); break;
    }
    i += 8 + len + (len & 1);
  }
  if (!data || fmt != 1 || bits != 16 || ch < 1) { fprintf(stderr, "need 16-bit PCM wav (fmt=%d bits=%d)\n", fmt, bits); exit(1); }
  size_t nf = dlen / (2 * ch);
  *nsamp = nf;
  int16_t *s = malloc(nf * sizeof(int16_t) + 2);
  int16_t *d = (int16_t *)data;
  for (size_t k = 0; k < nf; k++) {
    int32_t acc = 0; for (int c = 0; c < ch; c++) acc += d[k * ch + c];
    s[k] = (int16_t)(acc / ch);
  }
  free(b);
  return s;
}

int main(int argc, char **argv) {
  if (argc < 5) { fprintf(stderr, "usage: %s model.tzf vad.onnx [para.tpar] [tinylid.bin] <lang|auto> audio.wav\n", argv[0]); return 2; }
  const char *modelp = argv[1], *vadp = argv[2];
  const char *parap = NULL, *lidp = NULL; int a = 3;
  int left = argc - a;
  if (left >= 4) { parap = argv[a++]; lidp = argv[a++]; }
  else if (left == 3) { parap = argv[a++]; }
  const char *lang = argv[a++], *wavp = argv[a++];

  wasm_engine_t *engine = wasm_engine_new();
  wasmtime_store_t *store = wasmtime_store_new(engine, NULL, NULL);
  CTX = wasmtime_store_context(store);

  size_t wasm_len; uint8_t *wasm = readf("/root/tinyasr/tinyasr.wasm", &wasm_len);
  wasmtime_module_t *mod = NULL;
  wasmtime_error_t *e = wasmtime_module_new(engine, wasm, wasm_len, &mod);
  if (e) die_err(e);

  wasmtime_linker_t *linker = wasmtime_linker_new(engine);
  wasm_valtype_vec_t params; wasm_valtype_vec_new_empty(&params);
  wasm_valtype_t *rt = wasm_valtype_new_f64(); wasm_valtype_vec_t results; wasm_valtype_vec_new(&results, 1, &rt);
  wasm_functype_t *fty = wasm_functype_new(&params, &results);
  e = wasmtime_linker_define_func(linker, "env", 3, "now", 3, fty, now_cb, NULL, NULL);
  if (e) die_err(e);
  wasmtime_instance_t inst; wasm_trap_t *trap = NULL;
  e = wasmtime_linker_instantiate(linker, CTX, mod, &inst, &trap);
  if (e) die_err(e);
  if (trap) { fprintf(stderr, "instantiate trap\n"); return 1; }
  INST = inst;
  wasmtime_extern_t mexp2;
  if (!wasmtime_instance_export_get(CTX, &INST, "memory", 6, &mexp2)) { fprintf(stderr, "no memory\n"); return 1; }
  MEM = mexp2.of.memory;

  size_t mlen, vlen; uint8_t *mb = readf(modelp, &mlen), *vb = readf(vadp, &vlen);
  uint32_t mp = A(mlen), vp = A(vlen), ep = A(256);
  memcpy(M() + mp, mb, mlen); memcpy(M() + vp, vb, vlen); M()[ep] = 0;
  uint32_t m = call_ptr("tinyasr_load", (uint32_t[]){mp, mlen, vp, vlen, ep, 256}, 6);
  if (!m) { fprintf(stderr, "load failed: %s\n", M() + ep); return 1; }
  D(mp, mlen); D(vp, vlen);
  if (parap) {
    size_t plen; uint8_t *pb = readf(parap, &plen);
    uint32_t pp = A(plen), pe = A(256); memcpy(M() + pp, pb, plen);
    call_ptr("tinyasr_set_para", (uint32_t[]){m, pp, plen, pe, 256}, 5);
    D(pp, plen); D(pe, 256);
  }
  uint32_t nlangs = call_ptr("tinyasr_lang_count", (uint32_t[]){m}, 1);
  fprintf(stderr, "model languages (%u):", nlangs);
  for (uint32_t i = 0; i < nlangs; i++) {
    uint32_t lp = call_ptr("tinyasr_lang", (uint32_t[]){m, i}, 2);
    fprintf(stderr, " %s", M() + lp);
  }
  fprintf(stderr, "\n");

  int rate = 0; size_t ns = 0;
  int16_t *s = load_wav(wavp, &ns, &rate);
  float *pcm; size_t npcm;
  if (rate == 16000) {
    npcm = ns; pcm = malloc(npcm * 4); for (size_t i = 0; i < npcm; i++) pcm[i] = s[i] / 32768.0f;
  } else {
    double ratio = 16000.0 / rate; npcm = (size_t)(ns * ratio);
    pcm = malloc(npcm * 4);
    for (size_t i = 0; i < npcm; i++) {
      double x = i / ratio; size_t k = (size_t)x; double f = x - k;
      double a = s[k], b2 = (k + 1 < ns) ? s[k + 1] : a;
      pcm[i] = (float)((a + (b2 - a) * f) / 32768.0);
    }
  }
  free(s);

  char langbuf[32]; strncpy(langbuf, lang, 31); langbuf[31] = 0;
  if (!strcmp(lang, "auto") && lidp) {
    size_t llen; uint8_t *lb = readf(lidp, &llen);
    uint32_t lp = A(llen); memcpy(M() + lp, lb, llen);
    uint32_t lh = call_ptr("tinylid_load", (uint32_t[]){lp, llen}, 2);
    if (lh) {
      uint32_t cand = A(64); strcpy((char *)M() + cand, "en,ru,uk");
      uint32_t outp = A(64), probp = A(4);
      uint32_t ap = A(npcm * 4); memcpy(M() + ap, pcm, npcm * 4);
      /* int tinylid_detect(h, pcm, n, cand_list, out_lang, out_len, out_prob) */
      uint32_t r = call_ptr("tinylid_detect", (uint32_t[]){lh, ap, npcm, cand, outp, 64, probp}, 7);
      if (r == 1) {
        float pr; memcpy(&pr, M() + probp, 4);
        strncpy(langbuf, (char *)M() + outp, 31); langbuf[31] = 0;
        fprintf(stderr, "tinylid: %s (p=%.3f)\n", langbuf, pr);
      } else fprintf(stderr, "tinylid: code %u\n", r);
      D(ap, npcm * 4);
    } else fprintf(stderr, "tinylid load failed\n");
  }

  double t0 = now_s();
  uint32_t L = A(16); strcpy((char *)M() + L, langbuf);
  uint32_t ep2 = A(512); M()[ep2] = 0;
  uint32_t f = call_ptr("tinyasr_file_new", (uint32_t[]){m, L, 0, ep2, 512}, 5);
  if (!f) { fprintf(stderr, "file_new failed: %s\n", M() + ep2); return 1; }
  size_t chunk = 16000 * 5;
  for (size_t off = 0; off < npcm; off += chunk) {
    size_t cn = npcm - off < chunk ? npcm - off : chunk;
    uint32_t ap = A(cn * 4); memcpy(M() + ap, pcm + off, cn * 4);
    call_ptr("tinyasr_file_push", (uint32_t[]){f, ap, (uint32_t)cn}, 3);
    D(ap, cn * 4);
    for (;;) {
      uint32_t rp = call_ptr("tinyasr_file_next", (uint32_t[]){f}, 1);
      if (!rp) break;
      printf("%s\n", M() + rp); fflush(stdout);
    }
  }
  call_ptr("tinyasr_file_finish", (uint32_t[]){f}, 1);
  for (;;) {
    uint32_t rp = call_ptr("tinyasr_file_next", (uint32_t[]){f}, 1);
    if (!rp) break;
    printf("%s\n", M() + rp); fflush(stdout);
  }
  double t1 = now_s();
  fprintf(stderr, "audio %.2fs, decode %.2fs (%.1fx realtime)\n", npcm / 16000.0, t1 - t0, (npcm / 16000.0) / (t1 - t0));
  return 0;
}
