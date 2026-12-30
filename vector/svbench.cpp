// svbench -- load generator for sevecd: C connections send one query each for S seconds.
//   svbench --queries test.f32 --dim 768 --gt gt.i32 [--gtk 100] [--k 100] [--conc 1] [--secs 20]
//           [--host 127.0.0.1] [--port 9200] [--id-ge -1] [--nprobe 0] [--label x]
// gt.i32 holds gtk int32 row numbers for every query (the true nearest rows, nearest first).
// Prints one line: label, connections, queries per second, latency (ms) p50 p95 p99, recall@k.
#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

static bool bAll(int fd, void* p, size_t n, bool bSend) {
  char* c = (char*) p;
  while (n) {
    ssize_t r = bSend ? send(fd, c, n, MSG_NOSIGNAL) : recv(fd, c, n, 0);
    if (r <= 0) return false;
    c += r; n -= (size_t) r;
  }
  return true;
}

static std::vector<char> vFile(const std::string& name) {
  FILE* f = fopen(name.c_str(), "rb");
  if (!f) { fprintf(stderr, "svbench: cannot open %s\n", name.c_str()); exit(2); }
  fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  std::vector<char> v((size_t) n);
  if (fread(v.data(), 1, (size_t) n, f) != (size_t) n) { fprintf(stderr, "svbench: short read\n"); exit(2); }
  fclose(f);
  return v;
}

int main(int argc, char** argv) {
  std::string queries, gt, host = "127.0.0.1", label = "run";
  int dim = 0, gtk = 100, k = 100, conc = 1, secs = 20, port = 9200;
  long long idGe = -1; int nprobe = 0;
  for (int i = 1; i + 1 < argc; i += 2) {
    std::string a = argv[i], b = argv[i + 1];
    if (a == "--queries") queries = b; else if (a == "--gt") gt = b; else if (a == "--dim") dim = atoi(b.c_str());
    else if (a == "--gtk") gtk = atoi(b.c_str()); else if (a == "--k") k = atoi(b.c_str()); else if (a == "--conc") conc = atoi(b.c_str());
    else if (a == "--secs") secs = atoi(b.c_str()); else if (a == "--host") host = b; else if (a == "--port") port = atoi(b.c_str());
    else if (a == "--id-ge") idGe = atoll(b.c_str()); else if (a == "--label") label = b; else if (a == "--nprobe") nprobe = atoi(b.c_str());
  }
  if (queries.empty() || dim <= 0) { fprintf(stderr, "svbench: --queries <file> --dim <d>\n"); return 2; }
  std::vector<char> q = vFile(queries), g;
  if (!gt.empty()) g = vFile(gt);
  size_t nq = q.size() / (sizeof(float) * (size_t) dim);
  const int32_t* pg = g.empty() ? nullptr : (const int32_t*) g.data();
  if (pg && g.size() / (sizeof(int32_t) * (size_t) gtk) < nq) { fprintf(stderr, "svbench: gt has fewer queries\n"); return 2; }

  std::atomic<bool> stop(false);
  std::atomic<int> failed(0);
  std::vector<std::vector<float>> lat((size_t) conc);
  std::vector<long long> hits((size_t) conc, 0), asked((size_t) conc, 0);
  std::vector<std::thread> th;
  auto t0 = std::chrono::steady_clock::now();
  for (int c = 0; c < conc; c++) th.emplace_back([&, c] {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in sa{}; sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t) port); inet_pton(AF_INET, host.c_str(), &sa.sin_addr);
    int one = 1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    if (connect(fd, (sockaddr*) &sa, sizeof sa) != 0) { failed++; return; }
    std::vector<char> req(28 + sizeof(float) * (size_t) dim);
    uint32_t h[5] = {0x51564553u, 1u | ((uint32_t) nprobe << 16), (uint32_t) k, 1u, (uint32_t) dim};
    memcpy(req.data(), h, 20); memcpy(req.data() + 20, &idGe, 8);
    std::vector<int64_t> ids((size_t) k); std::vector<float> dist((size_t) k);
    size_t i = (nq * (size_t) c) / (size_t) conc;
    while (!stop.load(std::memory_order_relaxed)) {
      memcpy(req.data() + 28, q.data() + i * sizeof(float) * (size_t) dim, sizeof(float) * (size_t) dim);
      auto a = std::chrono::steady_clock::now();
      uint32_t r[2];
      if (!bAll(fd, req.data(), req.size(), true) || !bAll(fd, r, 8, false) || r[1] > (uint32_t) k ||
          !bAll(fd, ids.data(), 8 * (size_t) r[1], false) || !bAll(fd, dist.data(), 4 * (size_t) r[1], false)) { failed++; break; }
      auto b = std::chrono::steady_clock::now();
      lat[(size_t) c].push_back(std::chrono::duration<float, std::milli>(b - a).count());
      if (pg) {
        const int32_t* t = pg + i * (size_t) gtk;
        int kk = std::min(k, gtk);
        for (uint32_t x = 0; x < r[1]; x++) for (int y = 0; y < kk; y++) if (t[y] == (int32_t) ids[x]) { hits[(size_t) c]++; break; }
        asked[(size_t) c] += kk;
      }
      i = (i + 1) % nq;
    }
    close(fd);
  });
  std::this_thread::sleep_for(std::chrono::seconds(secs));
  stop = true;
  for (auto& t : th) t.join();
  double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::vector<float> all; long long hh = 0, aa = 0;
  for (int c = 0; c < conc; c++) { all.insert(all.end(), lat[(size_t) c].begin(), lat[(size_t) c].end()); hh += hits[(size_t) c]; aa += asked[(size_t) c]; }
  if (all.empty()) { printf("%s conc=%d FAILED\n", label.c_str(), conc); return 1; }
  std::sort(all.begin(), all.end());
  auto pc = [&](double p) { return all[std::min(all.size() - 1, (size_t) (p * (double) all.size()))]; };
  double sum = 0; for (float f : all) sum += f;
  // (the names of MLPerf Storage's vector database summary: throughput_qps, mean / p95 / p99 / p999 latency in ms)
  printf("%s conc=%d k=%d throughput_qps=%.1f mean_latency_ms=%.3f p50=%.2f p95_latency_ms=%.2f p99_latency_ms=%.2f p999_latency_ms=%.2f recall=%.4f n=%zu total_time_seconds=%.1f failed=%d\n",
         label.c_str(), conc, k, (double) all.size() / el, sum / (double) all.size(), pc(0.50), pc(0.95), pc(0.99), pc(0.999), aa ? (double) hh / (double) aa : -1.0, all.size(), el, failed.load());
  return 0;
}
