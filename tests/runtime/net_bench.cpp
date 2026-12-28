// Runtime C ABI networking benchmark gate (run only when networking/reactor changes).
// Measures inline-reactor and multi-reactor loopback TCP async RTT, UDP batch
// loopback throughput, and sharded timer pool reuse rate.
#include "net.h"
#include "task.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

zeno_runtime_net_addr make_ipv4_addr(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port) {
  zeno_runtime_net_addr addr{};
  addr.family = 4;
  addr.port = port;
  addr.addr[0] = a;
  addr.addr[1] = b;
  addr.addr[2] = c;
  addr.addr[3] = d;
  return addr;
}

void make_tcp_loopback_pair(zeno_runtime_net_socket **out_client,
                            zeno_runtime_net_socket **out_server) {
  zeno_runtime_net_socket *listener = nullptr;
  assert(zeno_runtime_net_socket_create(4, 1, &listener) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_set_option(listener, 2, 1) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_addr bind_addr = make_ipv4_addr(127, 0, 0, 1, 0);
  assert(zeno_runtime_net_socket_bind(listener, &bind_addr) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_listen(listener, 16) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_addr local_addr{};
  assert(zeno_runtime_net_socket_local_addr(listener, &local_addr) == ZENO_RUNTIME_HOST_OK);

  zeno_runtime_net_socket *client = nullptr;
  assert(zeno_runtime_net_socket_create(4, 1, &client) == ZENO_RUNTIME_HOST_OK);
  int32_t cst = zeno_runtime_net_socket_connect(client, &local_addr);
  assert(cst == ZENO_RUNTIME_HOST_OK || cst == ZENO_RUNTIME_HOST_WOULD_BLOCK);
  assert(zeno_runtime_net_socket_wait_ready(listener, 0, 2000000000ULL) == ZENO_RUNTIME_HOST_OK);

  zeno_runtime_net_socket *server = nullptr;
  zeno_runtime_net_addr peer{};
  assert(zeno_runtime_net_socket_accept(listener, &server, &peer) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_wait_ready(client, 1, 2000000000ULL) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_set_option(client, 1, 1) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_set_option(server, 1, 1) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_socket_release(listener);

  *out_client = client;
  *out_server = server;
}

struct PingPongCtx {
  zeno_runtime_net_socket *client{nullptr};
  zeno_runtime_net_socket *server{nullptr};
  size_t total_rounds{0};
  size_t server_done{0};
  size_t server_read_off{0};
  size_t server_write_off{0};
  bool server_writing{false};
  uint8_t server_buf[64]{};

  size_t client_done{0};
  size_t client_write_off{0};
  size_t client_read_off{0};
  bool client_reading{false};
  uint8_t client_tx[64]{};
  uint8_t client_rx[64]{};
  Clock::time_point round_start{};
  std::vector<int64_t> rtt_ns;
};

int32_t echo_server_task(void *raw) noexcept {
  auto *ctx = static_cast<PingPongCtx *>(raw);
  uint64_t tok = zeno_runtime_task_current_task();
  assert(tok != 0);

  while (ctx->server_done < ctx->total_rounds) {
    if (!ctx->server_writing) {
      while (ctx->server_read_off < sizeof(ctx->server_buf)) {
        size_t n = 0;
        int32_t st = zeno_runtime_net_socket_poll_read(
            ctx->server,
            ctx->server_buf + ctx->server_read_off,
            sizeof(ctx->server_buf) - ctx->server_read_off,
            0,
            tok,
            &n);
        if (st == ZENO_RUNTIME_HOST_WOULD_BLOCK) return 0;
        assert(st == ZENO_RUNTIME_HOST_OK && n > 0);
        ctx->server_read_off += n;
      }
      ctx->server_writing = true;
      ctx->server_write_off = 0;
    }
    while (ctx->server_write_off < sizeof(ctx->server_buf)) {
      size_t n = 0;
      int32_t st = zeno_runtime_net_socket_poll_write(
          ctx->server,
          ctx->server_buf + ctx->server_write_off,
          sizeof(ctx->server_buf) - ctx->server_write_off,
          tok,
          &n);
      if (st == ZENO_RUNTIME_HOST_WOULD_BLOCK) return 0;
      assert(st == ZENO_RUNTIME_HOST_OK && n > 0);
      ctx->server_write_off += n;
    }
    ctx->server_writing = false;
    ctx->server_read_off = 0;
    ctx->server_done++;
  }
  return 1;
}

int32_t echo_client_task(void *raw) noexcept {
  auto *ctx = static_cast<PingPongCtx *>(raw);
  uint64_t tok = zeno_runtime_task_current_task();
  assert(tok != 0);

  while (ctx->client_done < ctx->total_rounds) {
    if (!ctx->client_reading) {
      if (ctx->client_write_off == 0) {
        ctx->round_start = Clock::now();
      }
      while (ctx->client_write_off < sizeof(ctx->client_tx)) {
        size_t n = 0;
        int32_t st = zeno_runtime_net_socket_poll_write(
            ctx->client,
            ctx->client_tx + ctx->client_write_off,
            sizeof(ctx->client_tx) - ctx->client_write_off,
            tok,
            &n);
        if (st == ZENO_RUNTIME_HOST_WOULD_BLOCK) return 0;
        assert(st == ZENO_RUNTIME_HOST_OK && n > 0);
        ctx->client_write_off += n;
      }
      ctx->client_reading = true;
      ctx->client_read_off = 0;
    }
    while (ctx->client_read_off < sizeof(ctx->client_rx)) {
      size_t n = 0;
      int32_t st = zeno_runtime_net_socket_poll_read(
          ctx->client,
          ctx->client_rx + ctx->client_read_off,
          sizeof(ctx->client_rx) - ctx->client_read_off,
          0,
          tok,
          &n);
      if (st == ZENO_RUNTIME_HOST_WOULD_BLOCK) return 0;
      assert(st == ZENO_RUNTIME_HOST_OK && n > 0);
      ctx->client_read_off += n;
    }
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                  Clock::now() - ctx->round_start)
                  .count();
    ctx->rtt_ns.push_back(ns);
    ctx->client_reading = false;
    ctx->client_write_off = 0;
    ctx->client_done++;
  }
  return 1;
}

void bench_tcp_ping_pong(const char *label, zeno_runtime_task_scheduler *sched, size_t rounds) {
  PingPongCtx ctx{};
  ctx.total_rounds = rounds;
  ctx.rtt_ns.reserve(rounds);
  std::memset(ctx.client_tx, 0x5A, sizeof(ctx.client_tx));
  make_tcp_loopback_pair(&ctx.client, &ctx.server);

  auto t0 = Clock::now();
  auto *srv = zeno_runtime_task_spawn(sched, echo_server_task, &ctx);
  auto *cli = zeno_runtime_task_spawn(sched, echo_client_task, &ctx);
  assert(srv != nullptr && cli != nullptr);
  assert(zeno_runtime_task_wait(cli) == 0);
  assert(zeno_runtime_task_wait(srv) == 0);
  double secs = std::chrono::duration<double>(Clock::now() - t0).count();

  assert(ctx.rtt_ns.size() == rounds);
  std::sort(ctx.rtt_ns.begin(), ctx.rtt_ns.end());
  int64_t p50 = ctx.rtt_ns[rounds / 2];
  int64_t p99 = ctx.rtt_ns[(rounds * 99) / 100];
  std::printf("net_bench.%s rounds=%zu p50_ns=%lld p99_ns=%lld rps=%.0f\n",
              label,
              rounds,
              static_cast<long long>(p50),
              static_cast<long long>(p99),
              static_cast<double>(rounds) / (secs > 0.0 ? secs : 1e-9));

  zeno_runtime_task_release(cli);
  zeno_runtime_task_release(srv);
  zeno_runtime_net_socket_release(ctx.client);
  zeno_runtime_net_socket_release(ctx.server);
}

struct TimerBurstCtx {
  size_t count{0};
  size_t done{0};
  zeno_runtime_timer *active{nullptr};
};

int32_t timer_burst_task(void *raw) noexcept {
  auto *ctx = static_cast<TimerBurstCtx *>(raw);
  uint64_t tok = zeno_runtime_task_current_task();
  assert(tok != 0);
  while (ctx->done < ctx->count) {
    if (ctx->active == nullptr) {
      ctx->active = zeno_runtime_task_timer_create(0, tok);
      assert(ctx->active != nullptr);
    }
    if (zeno_runtime_task_timer_poll(ctx->active, tok) == 0) {
      return 0;
    }
    zeno_runtime_task_timer_release(ctx->active);
    ctx->active = nullptr;
    ctx->done++;
  }
  return 1;
}

void bench_udp_batch(size_t batches) {
  zeno_runtime_net_socket *tx = nullptr;
  zeno_runtime_net_socket *rx = nullptr;
  assert(zeno_runtime_net_socket_create(4, 3, &tx) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_create(4, 3, &rx) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_addr bind_addr = make_ipv4_addr(127, 0, 0, 1, 0);
  assert(zeno_runtime_net_socket_bind(tx, &bind_addr) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_bind(rx, &bind_addr) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_addr rx_addr{};
  assert(zeno_runtime_net_socket_local_addr(rx, &rx_addr) == ZENO_RUNTIME_HOST_OK);

  constexpr size_t kBatch = 8;
  uint8_t tx_bufs[kBatch][64]{};
  uint8_t rx_bufs[kBatch][64]{};
  zeno_runtime_udp_packet tx_pkts[kBatch]{};
  zeno_runtime_udp_packet rx_pkts[kBatch]{};
  for (size_t i = 0; i < kBatch; ++i) {
    std::memset(tx_bufs[i], static_cast<int>(i + 1), sizeof(tx_bufs[i]));
    tx_pkts[i] = {tx_bufs[i], sizeof(tx_bufs[i]), 0, rx_addr};
    rx_pkts[i] = {rx_bufs[i], sizeof(rx_bufs[i]), 0, {}};
  }

  auto t0 = Clock::now();
  size_t total_pkts = 0;
  for (size_t b = 0; b < batches; ++b) {
    size_t sent = 0;
    assert(zeno_runtime_net_socket_send_batch(tx, tx_pkts, kBatch, &sent) == ZENO_RUNTIME_HOST_OK);
    assert(sent == kBatch);
    size_t got = 0;
    while (got < sent) {
      size_t n = 0;
      int32_t st = zeno_runtime_net_socket_recv_batch(rx, rx_pkts, kBatch - got, &n);
      if (st == ZENO_RUNTIME_HOST_WOULD_BLOCK) {
        assert(zeno_runtime_net_socket_wait_ready(rx, 0, 2000000000ULL) == ZENO_RUNTIME_HOST_OK);
        continue;
      }
      assert(st == ZENO_RUNTIME_HOST_OK && n > 0);
      got += n;
    }
    total_pkts += got;
  }
  double secs = std::chrono::duration<double>(Clock::now() - t0).count();
  std::printf("net_bench.udp_batch_8 packets=%zu pps=%.0f\n",
              total_pkts,
              static_cast<double>(total_pkts) / (secs > 0.0 ? secs : 1e-9));

  zeno_runtime_net_socket_release(tx);
  zeno_runtime_net_socket_release(rx);
}

}  // namespace

int main() {
  // 1. Single-thread inline reactor TCP loopback async ping-pong
  auto *inline_sched = zeno_runtime_task_scheduler_create_single_thread(1);
  assert(inline_sched != nullptr);
  bench_tcp_ping_pong("tcp_inline", inline_sched, 512);

  // 2. High-frequency timer pool cycle & hit-rate assertion
  zeno_runtime_net_metrics before{};
  zeno_runtime_net_metrics_snapshot(&before);
  TimerBurstCtx tctx{};
  tctx.count = 1024;
  auto t0 = Clock::now();
  auto *tt = zeno_runtime_task_spawn(inline_sched, timer_burst_task, &tctx);
  assert(tt != nullptr);
  assert(zeno_runtime_task_wait(tt) == 0);
  double tsecs = std::chrono::duration<double>(Clock::now() - t0).count();
  zeno_runtime_task_release(tt);

  zeno_runtime_net_metrics after{};
  zeno_runtime_net_metrics_snapshot(&after);
  uint64_t hits = after.timer_pool_hits - before.timer_pool_hits;
  uint64_t misses = after.timer_pool_misses - before.timer_pool_misses;
  assert(hits > 0);
  std::printf("net_bench.timer_pool timers=%zu hits=%llu misses=%llu ops_per_sec=%.0f\n",
              tctx.count,
              static_cast<unsigned long long>(hits),
              static_cast<unsigned long long>(misses),
              static_cast<double>(tctx.count) / (tsecs > 0.0 ? tsecs : 1e-9));
  zeno_runtime_task_scheduler_release(inline_sched);

  // 3. Multi-reactor (2 workers, 2 reactors) TCP loopback async ping-pong
  auto *mt_sched = zeno_runtime_task_scheduler_create_with_config(2, 1, 2);
  assert(mt_sched != nullptr);
  bench_tcp_ping_pong("tcp_mt_2r", mt_sched, 512);
  zeno_runtime_task_scheduler_release(mt_sched);

  // 4. UDP 8-packet batch loopback
  bench_udp_batch(256);

  return 0;
}
