// SPDX-License-Identifier: BSD-2-Clause-Patent
// Persistent Data store of zeus, offline, with the driver's own code (drivers/RamBlock SeedDisk.h, PersistOverlay.h).
//   store-tool identity SEED.dbr            the seed identity the driver writes into the store's header
//   store-tool make RAW SEED.dbr OUT        OUT/head.bin (header + bitmap), OUT/data.bin and OUT/runs.txt ("window block, count" per run) for the disk RAW
//   store-tool check RAW SEED.dbr OUT       opens OUT as the driver would and compares every page with RAW
#include <algorithm>
#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include "PersistOverlay.h"
#include "SeedDisk.h"

[[noreturn]] static void stop(const char *why) { fprintf(stderr, "STOP: %s\n", why); exit(1); }
struct Allocate { uint8_t *allocate() { return static_cast<uint8_t *>(malloc(4096)); } };
struct Run { uint64_t block; uint64_t count; uint64_t at; };
static const uint8_t kZero[4096] = {};

static std::vector<uint8_t> load(const std::string &path) {
  FILE *f = fopen(path.c_str(), "rb"); if (!f) stop(path.c_str());
  std::vector<uint8_t> v; uint8_t b[65536]; size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) v.insert(v.end(), b, b + n);
  fclose(f); return v;
}
static void seedOf(const std::vector<uint8_t> &blob, SeedDisk &d, uint8_t hash[32]) {
  uint64_t size = 0, nonzero = 0; Allocate ops;
  if (!ramPackedLayout(blob.data(), blob.size(), &size) || !seedCountNonzero(blob.data(), blob.size(), &nonzero)) stop("not a packed seed");
  d.bytes = size; d.capacity = nonzero; d.index = new uint64_t[nonzero + 1]; d.page = new uint8_t *[nonzero + 1];
  if (!seedImportSparse(d, blob.data(), blob.size(), ops)) stop("seed import");
  CC_SHA256_CTX c;
  seedIdentity(d, c, [](CC_SHA256_CTX &x) { CC_SHA256_Init(&x); }, [](CC_SHA256_CTX &x, const void *p, size_t n) { CC_SHA256_Update(&x, p, (CC_LONG)n); },
               [](CC_SHA256_CTX &x, uint8_t *out) { CC_SHA256_Final(out, &x); }, hash);
}
static void readPages(int fd, uint64_t page, uint64_t n, uint8_t *to) {
  if (pread(fd, to, n * 4096, off_t(page * 4096)) != ssize_t(n * 4096)) stop("short read of the disk");
}
struct Files {   // the window made of head.bin and the runs in data.bin; anything else reads as an error, as nothing may ask for it
  int head, data; uint64_t headBlocks; std::vector<Run> runs;
  bool read(uint64_t block, uint32_t count, void *to) {
    if (block + count <= headBlocks) return pread(head, to, size_t(count) * 4096, off_t(block * 4096)) == ssize_t(count) * 4096;
    size_t lo = 0, hi = runs.size();
    while (lo < hi) { size_t mid = (lo + hi) / 2; if (runs[mid].block + runs[mid].count <= block) lo = mid + 1; else hi = mid; }
    if (lo == runs.size() || runs[lo].block > block || block + count > runs[lo].block + runs[lo].count) return false;
    return pread(data, to, size_t(count) * 4096, off_t((runs[lo].at + block - runs[lo].block) * 4096)) == ssize_t(count) * 4096;
  }
  bool write(uint64_t, uint32_t, const void *) { return false; }
  bool sync() { return false; }
};
int main(int argc, char **argv) {
  const std::string what = argc > 1 ? argv[1] : "";
  if (!(what == "identity" && argc == 3) && !((what == "make" || what == "check") && argc == 5)) stop("usage: identity SEED | make|check RAW SEED OUT");
  uint8_t hash[32]; SeedDisk seed; const std::vector<uint8_t> blob = load(argv[what == "identity" ? 2 : 3]);
  seedOf(blob, seed, hash);
  const uint64_t pages = seed.bytes / 4096, bb = persist::bitmapBlocks(pages);
  printf("seed: %llu GiB, %llu pages with content, identity ", seed.bytes >> 30, seed.count); for (uint8_t b : hash) printf("%02x", b); printf("\n");
  if (what == "identity") return 0;
  const int raw = open(argv[2], O_RDONLY); struct stat st;
  if (raw < 0 || fstat(raw, &st) || uint64_t(st.st_size) != seed.bytes) stop("the disk and the seed differ in size");
  const std::string out = argv[4]; std::vector<uint8_t> bits(bb * 4096), buffer(1024 * 4096);
  if (what == "make") {
    // Pages with data in the file or in the seed are compared; the rest is zero in both.
    auto want = [&](uint64_t i, const uint8_t *page) { const uint8_t *s = seed.find(i); return memcmp(page, s ? s : kZero, 4096) != 0; };
    std::vector<uint64_t> present; off_t at = 0;
    for (uint64_t k = 0; k < seed.count; ++k) { uint8_t p[4096]; readPages(raw, seed.index[k], 1, p); if (want(seed.index[k], p)) present.push_back(seed.index[k]); }
    while (at < st.st_size) {
      const off_t from = lseek(raw, at, SEEK_DATA); if (from < 0) break;
      off_t to = lseek(raw, from, SEEK_HOLE); if (to < 0) to = st.st_size;
      for (uint64_t i = uint64_t(from) / 4096, end = (uint64_t(to) + 4095) / 4096; i < end;) {
        const uint64_t n = std::min<uint64_t>(1024, end - i); readPages(raw, i, n, buffer.data());
        for (uint64_t k = 0; k < n; ++k) if (!seed.find(i + k) && want(i + k, &buffer[k * 4096])) present.push_back(i + k);
        i += n;
      }
      at = to;
    }
    std::sort(present.begin(), present.end());
    std::vector<Run> runs; uint64_t total = 0;   // small gaps are written too (their pages are then present with the disk's own content)
    for (uint64_t i : present) {
      if (!runs.empty() && i - (runs.back().block + runs.back().count) <= 256 && i >= runs.back().block + runs.back().count) runs.back().count = i + 1 - runs.back().block;
      else runs.push_back({i, 1, 0});
    }
    FILE *data = fopen((out + "/data.bin").c_str(), "wb"), *list = fopen((out + "/runs.txt").c_str(), "w"), *head = fopen((out + "/head.bin").c_str(), "wb");
    if (!data || !list || !head) stop("cannot write OUT");
    for (Run &r : runs) {
      for (uint64_t i = r.block; i < r.block + r.count; ++i) bits[i >> 3] |= uint8_t(1u << (i & 7));
      for (uint64_t i = 0; i < r.count;) {
        const uint64_t n = std::min<uint64_t>(1024, r.count - i); readPages(raw, r.block + i, n, buffer.data());
        if (fwrite(buffer.data(), 4096, n, data) != n) stop("write"); i += n;
      }
      fprintf(list, "%llu %llu\n", persist::pageBlock(pages, r.block), r.count); total += r.count;
    }
    uint8_t block[4096]; persist::encodeHeader(block, pages, hash, 1);
    if (fwrite(block, 4096, 1, head) != 1 || fwrite(bits.data(), 4096, bb, head) != bb || fclose(head) || fclose(data) || fclose(list)) stop("write");
    printf("made: %zu pages differ, %zu runs, %llu MiB of data, header + bitmap %llu blocks, window %llu blocks\n", present.size(), runs.size(), total >> 8, 1 + bb, persist::windowBlocks(pages));
    return 0;
  }
  Files files{open((out + "/head.bin").c_str(), O_RDONLY), open((out + "/data.bin").c_str(), O_RDONLY), 1 + bb, {}};
  FILE *list = fopen((out + "/runs.txt").c_str(), "r"); if (!list || files.head < 0 || files.data < 0) stop("OUT is incomplete");
  Run r{0, 0, 0}; while (fscanf(list, "%llu %llu", &r.block, &r.count) == 2) { files.runs.push_back(r); r.at += r.count; }
  persist::Overlay overlay;
  if (overlay.open(files, pages, hash, false, bits.data()) != persist::Open::Resumed) stop("the driver would not resume this store");
  uint64_t compared = 0, overlaid = 0; off_t at = 0; uint8_t a[4096], b[4096];
  auto compare = [&](uint64_t i) {
    readPages(raw, i, 1, a);
    if (overlay.has(i)) { if (!files.read(persist::pageBlock(pages, i), 1, b)) stop("a present page is not in the data"); ++overlaid; }
    else { const uint8_t *s = seed.find(i); memcpy(b, s ? s : kZero, 4096); }
    if (memcmp(a, b, 4096)) stop("a page differs"); ++compared;
  };
  for (uint64_t k = 0; k < seed.count; ++k) compare(seed.index[k]);
  for (uint64_t i = 0; i < pages; ++i) if (overlay.has(i)) compare(i);
  while (at < st.st_size) {
    const off_t from = lseek(raw, at, SEEK_DATA); if (from < 0) break;
    off_t to = lseek(raw, from, SEEK_HOLE); if (to < 0) to = st.st_size;
    for (uint64_t i = uint64_t(from) / 4096, end = (uint64_t(to) + 4095) / 4096; i < end; ++i) compare(i);
    at = to;
  }
  printf("check: %llu page comparisons, %llu from the store, %llu present: STORE_OK\n", compared, overlaid, overlay.present);
}
