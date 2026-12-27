#include "net.h"
#include "task.h"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>

namespace {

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

struct AsyncNetCtx {
  zeno_runtime_net_socket *listener;
  zeno_runtime_net_addr connect_addr;
  std::atomic<int> step{0};
  zeno_runtime_net_socket *client{nullptr};
  zeno_runtime_net_socket *accepted{nullptr};
  uint64_t connect_phase{0};
  bool client_connected{false};
  bool server_accepted{false};
  char echoed[16]{};
  size_t echoed_len{0};
};

int32_t client_echo_task(void *raw) noexcept {
  auto *ctx = static_cast<AsyncNetCtx *>(raw);
  uint64_t tok = zeno_runtime_task_current_task();
  assert(tok != 0);

  if (!ctx->client_connected) {
    int32_t st = zeno_runtime_net_socket_poll_connect(
        ctx->client, &ctx->connect_addr, &ctx->connect_phase, tok);
    if (st == ZENO_RUNTIME_HOST_WOULD_BLOCK) {
      return 0;
    }
    assert(st == ZENO_RUNTIME_HOST_OK);
    ctx->client_connected = true;
  }

  if (ctx->step.load() == 0) {
    const char msg[] = "ping";
    size_t written = 0;
    int32_t st = zeno_runtime_net_socket_poll_write(
        ctx->client, reinterpret_cast<const uint8_t *>(msg), 4, tok, &written);
    if (st == ZENO_RUNTIME_HOST_WOULD_BLOCK) {
      return 0;
    }
    assert(st == ZENO_RUNTIME_HOST_OK);
    assert(written == 4);
    ctx->step.store(1);
  }

  size_t n = 0;
  int32_t st = zeno_runtime_net_socket_poll_read(
      ctx->client, reinterpret_cast<uint8_t *>(ctx->echoed), sizeof(ctx->echoed), 0, tok, &n);
  if (st == ZENO_RUNTIME_HOST_WOULD_BLOCK) {
    return 0;
  }
  assert(st == ZENO_RUNTIME_HOST_OK);
  assert(n == 4);
  ctx->echoed_len = n;
  return 1;
}

int32_t server_echo_task(void *raw) noexcept {
  auto *ctx = static_cast<AsyncNetCtx *>(raw);
  uint64_t tok = zeno_runtime_task_current_task();
  assert(tok != 0);

  if (!ctx->server_accepted) {
    zeno_runtime_net_addr peer{};
    int32_t st = zeno_runtime_net_socket_poll_accept(ctx->listener, tok, &ctx->accepted, &peer);
    if (st == ZENO_RUNTIME_HOST_WOULD_BLOCK) {
      return 0;
    }
    assert(st == ZENO_RUNTIME_HOST_OK);
    assert(ctx->accepted != nullptr);
    ctx->server_accepted = true;
  }

  uint8_t buf[16]{};
  size_t n = 0;
  int32_t rst = zeno_runtime_net_socket_poll_read(ctx->accepted, buf, sizeof(buf), 0, tok, &n);
  if (rst == ZENO_RUNTIME_HOST_WOULD_BLOCK) {
    return 0;
  }
  assert(rst == ZENO_RUNTIME_HOST_OK);
  assert(n == 4);
  assert(std::memcmp(buf, "ping", 4) == 0);

  const uint8_t pong[] = {'p', 'o', 'n', 'g'};
  size_t wn = 0;
  while (wn == 0) {
    int32_t wst = zeno_runtime_net_socket_write(ctx->accepted, pong, 4, &wn);
    if (wst == ZENO_RUNTIME_HOST_WOULD_BLOCK) {
      assert(zeno_runtime_net_socket_wait_ready(ctx->accepted, 1, 2000000000ULL) ==
             ZENO_RUNTIME_HOST_OK);
      continue;
    }
    assert(wst == ZENO_RUNTIME_HOST_OK);
  }
  assert(wn == 4);
  return 1;
}

struct TimerCtx {
  zeno_runtime_timer *timer{nullptr};
  std::atomic<int> fires{0};
};

int32_t timer_wait_task(void *raw) noexcept {
  auto *ctx = static_cast<TimerCtx *>(raw);
  uint64_t tok = zeno_runtime_task_current_task();
  assert(tok != 0);
  if (ctx->timer == nullptr) {
    ctx->timer = zeno_runtime_task_timer_create(15000000ULL, tok);
    assert(ctx->timer != nullptr);
  }
  if (zeno_runtime_task_timer_poll(ctx->timer, tok) == 0) {
    return 0;
  }
  ctx->fires.fetch_add(1);
  return 1;
}

}  // namespace

int main() {
  // 1. Multi-reactor scheduler + timer test
  auto *sched = zeno_runtime_task_scheduler_create_with_config(2, 1, 2);
  assert(sched != nullptr);

  TimerCtx tctx{};
  auto *tt = zeno_runtime_task_spawn(sched, timer_wait_task, &tctx);
  assert(tt != nullptr);
  assert(zeno_runtime_task_wait(tt) == 0);
  assert(tctx.fires.load() == 1);
  zeno_runtime_task_timer_release(tctx.timer);
  zeno_runtime_task_release(tt);

  // 2. Async reactor TCP echo + local/peer addr + options
  zeno_runtime_net_socket *listener = nullptr;
  assert(zeno_runtime_net_socket_create(4, 1, &listener) == ZENO_RUNTIME_HOST_OK);
  assert(listener != nullptr);
  assert(zeno_runtime_net_socket_set_option(listener, 2, 1) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_addr bind_addr = make_ipv4_addr(127, 0, 0, 1, 0);
  assert(zeno_runtime_net_socket_bind(listener, &bind_addr) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_listen(listener, 16) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_addr local_addr{};
  assert(zeno_runtime_net_socket_local_addr(listener, &local_addr) == ZENO_RUNTIME_HOST_OK);
  assert(local_addr.family == 4);
  assert(local_addr.port != 0);

  zeno_runtime_net_socket *client = nullptr;
  assert(zeno_runtime_net_socket_create(4, 1, &client) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_set_option(client, 1, 1) == ZENO_RUNTIME_HOST_OK);

  AsyncNetCtx nctx{};
  nctx.listener = listener;
  nctx.connect_addr = local_addr;
  nctx.client = client;

  auto *srv_task = zeno_runtime_task_spawn(sched, server_echo_task, &nctx);
  auto *cli_task = zeno_runtime_task_spawn(sched, client_echo_task, &nctx);
  assert(srv_task != nullptr && cli_task != nullptr);
  assert(zeno_runtime_task_wait(cli_task) == 0);
  assert(zeno_runtime_task_wait(srv_task) == 0);
  assert(nctx.echoed_len == 4);
  assert(std::memcmp(nctx.echoed, "pong", 4) == 0);

  zeno_runtime_net_addr peer_addr{};
  assert(zeno_runtime_net_socket_peer_addr(client, &peer_addr) == ZENO_RUNTIME_HOST_OK);
  assert(peer_addr.port == local_addr.port);

  assert(zeno_runtime_net_socket_shutdown(client, 2) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_socket_release(nctx.accepted);
  zeno_runtime_net_socket_release(client);
  zeno_runtime_net_socket_release(listener);
  zeno_runtime_task_release(srv_task);
  zeno_runtime_task_release(cli_task);

  // 3. UDP loopback send/recv
  zeno_runtime_net_socket *udp_a = nullptr;
  zeno_runtime_net_socket *udp_b = nullptr;
  assert(zeno_runtime_net_socket_create(4, 3, &udp_a) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_create(4, 3, &udp_b) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_addr udp_bind = make_ipv4_addr(127, 0, 0, 1, 0);
  assert(zeno_runtime_net_socket_bind(udp_a, &udp_bind) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_bind(udp_b, &udp_bind) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_addr addr_b{};
  assert(zeno_runtime_net_socket_local_addr(udp_b, &addr_b) == ZENO_RUNTIME_HOST_OK);

  const uint8_t dgram[] = {'d', 'g', 'm'};
  size_t sent = 0;
  assert(zeno_runtime_net_socket_send_to(udp_a, dgram, 3, &addr_b, &sent) == ZENO_RUNTIME_HOST_OK);
  assert(sent == 3);
  assert(zeno_runtime_net_socket_wait_ready(udp_b, 0, 2000000000ULL) == ZENO_RUNTIME_HOST_OK);
  uint8_t rbuf[16]{};
  size_t rlen = 0;
  zeno_runtime_net_addr src{};
  assert(zeno_runtime_net_socket_recv_from(udp_b, rbuf, sizeof(rbuf), 0, &rlen, &src) ==
         ZENO_RUNTIME_HOST_OK);
  assert(rlen == 3);
  assert(std::memcmp(rbuf, "dgm", 3) == 0);
  zeno_runtime_net_socket_release(udp_a);
  zeno_runtime_net_socket_release(udp_b);

  // 4. DNS numeric + localhost lookup & free + ABI status code invariants
  static_assert(ZENO_RUNTIME_HOST_WOULD_BLOCK == 12);
  static_assert(ZENO_RUNTIME_HOST_NETWORK_UNREACHABLE == 19);
  static_assert(ZENO_RUNTIME_HOST_TIMED_OUT == 20);
  static_assert(ZENO_RUNTIME_HOST_BROKEN_PIPE == 21);
  static_assert(ZENO_RUNTIME_HOST_UNSUPPORTED == 22);
  static_assert(ZENO_RUNTIME_HOST_HOST_RESOLUTION_FAILED == 23);
  static_assert(ZENO_RUNTIME_HOST_MESSAGE_TOO_LARGE == 24);
  zeno_runtime_dns_addr_list dns{};
  const char host[] = "127.0.0.1";
  assert(zeno_runtime_net_resolve_host(
             reinterpret_cast<const uint8_t *>(host), sizeof(host) - 1, 8080, &dns) ==
         ZENO_RUNTIME_HOST_OK);
  assert(dns.count >= 1);
  assert(dns.addrs != nullptr);
  assert(dns.addrs[0].port == 8080);
  zeno_runtime_net_dns_list_free(&dns);
  assert(dns.addrs == nullptr && dns.count == 0);

  // 5. Async vectored poll write & cancel-op safety smoke on loopback TCP
  zeno_runtime_net_socket *vl = nullptr;
  assert(zeno_runtime_net_socket_create(4, 1, &vl) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_addr vbind = make_ipv4_addr(127, 0, 0, 1, 0);
  assert(zeno_runtime_net_socket_bind(vl, &vbind) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_listen(vl, 8) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_addr vaddr{};
  assert(zeno_runtime_net_socket_local_addr(vl, &vaddr) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_socket *vc = nullptr;
  assert(zeno_runtime_net_socket_create(4, 1, &vc) == ZENO_RUNTIME_HOST_OK);
  int32_t vcst = zeno_runtime_net_socket_connect(vc, &vaddr);
  assert(vcst == ZENO_RUNTIME_HOST_OK || vcst == ZENO_RUNTIME_HOST_WOULD_BLOCK);
  assert(zeno_runtime_net_socket_wait_ready(vl, 0, 2000000000ULL) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_socket *vs = nullptr;
  zeno_runtime_net_addr vpeer{};
  assert(zeno_runtime_net_socket_accept(vl, &vs, &vpeer) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_wait_ready(vc, 1, 2000000000ULL) == ZENO_RUNTIME_HOST_OK);
  const uint8_t seg0[] = {'a', 'b'};
  const uint8_t seg1[] = {'c', 'd', 'e'};
  zeno_runtime_io_vec iovs[2] = {{seg0, 2}, {seg1, 3}};
  size_t vw = 0;
  assert(zeno_runtime_net_socket_poll_write_vectored(vc, iovs, 2, 0, &vw) == ZENO_RUNTIME_HOST_OK);
  assert(vw == 5);
  assert(zeno_runtime_net_socket_wait_ready(vs, 0, 2000000000ULL) == ZENO_RUNTIME_HOST_OK);
  uint8_t vbuf[8]{};
  size_t vr = 0;
  assert(zeno_runtime_net_socket_read(vs, vbuf, sizeof(vbuf), 0, &vr) == ZENO_RUNTIME_HOST_OK);
  assert(vr == 5 && std::memcmp(vbuf, "abcde", 5) == 0);
  zeno_runtime_net_socket_cancel_op(vs, 0);
  zeno_runtime_net_socket_cancel_op(vc, 1);
  zeno_runtime_net_socket_release(vs);
  zeno_runtime_net_socket_release(vc);
  zeno_runtime_net_socket_release(vl);

  // 6. Unix socket pair & Unix datagram pair (POSIX) or Unsupported (Windows)
  zeno_runtime_net_socket *u0 = nullptr;
  zeno_runtime_net_socket *u1 = nullptr;
  int32_t ust = zeno_runtime_net_socket_pair(&u0, &u1);
#if defined(_WIN32)
  assert(ust == ZENO_RUNTIME_HOST_UNSUPPORTED);
  int32_t udst = zeno_runtime_net_socket_pair_dgram(&u0, &u1);
  assert(udst == ZENO_RUNTIME_HOST_UNSUPPORTED);
#else
  assert(ust == ZENO_RUNTIME_HOST_OK);
  const uint8_t umsg[] = {'u', 'x'};
  size_t uwn = 0;
  assert(zeno_runtime_net_socket_write(u0, umsg, 2, &uwn) == ZENO_RUNTIME_HOST_OK);
  assert(uwn == 2);
  assert(zeno_runtime_net_socket_wait_ready(u1, 0, 2000000000ULL) == ZENO_RUNTIME_HOST_OK);
  uint8_t urbuf[8]{};
  size_t urn = 0;
  assert(zeno_runtime_net_socket_read(u1, urbuf, sizeof(urbuf), 0, &urn) == ZENO_RUNTIME_HOST_OK);
  assert(urn == 2 && urbuf[0] == 'u' && urbuf[1] == 'x');
  zeno_runtime_net_socket_release(u0);
  zeno_runtime_net_socket_release(u1);

  zeno_runtime_net_socket *d0 = nullptr;
  zeno_runtime_net_socket *d1 = nullptr;
  assert(zeno_runtime_net_socket_pair_dgram(&d0, &d1) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_write(d0, umsg, 2, &uwn) == ZENO_RUNTIME_HOST_OK);
  assert(uwn == 2);
  assert(zeno_runtime_net_socket_wait_ready(d1, 0, 2000000000ULL) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_read(d1, urbuf, sizeof(urbuf), 0, &urn) == ZENO_RUNTIME_HOST_OK);
  assert(urn == 2 && urbuf[0] == 'u' && urbuf[1] == 'x');
  zeno_runtime_net_socket_release(d0);
  zeno_runtime_net_socket_release(d1);
#endif

  // 7. Keepalive config, UDP batch send/recv, single-thread inline scheduler & metrics
  zeno_runtime_net_socket *ka_sock = nullptr;
  assert(zeno_runtime_net_socket_create(4, 1, &ka_sock) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_set_keepalive_config(ka_sock, 30, 5, 3) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_socket_release(ka_sock);

  zeno_runtime_net_socket *bu0 = nullptr;
  zeno_runtime_net_socket *bu1 = nullptr;
  assert(zeno_runtime_net_socket_create(4, 3, &bu0) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_create(4, 3, &bu1) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_addr bu_bind = make_ipv4_addr(127, 0, 0, 1, 0);
  assert(zeno_runtime_net_socket_bind(bu0, &bu_bind) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_net_socket_bind(bu1, &bu_bind) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_net_addr bu1_addr{};
  assert(zeno_runtime_net_socket_local_addr(bu1, &bu1_addr) == ZENO_RUNTIME_HOST_OK);

  uint8_t p0[] = {'p', '0'};
  uint8_t p1[] = {'p', '1', '!'};
  zeno_runtime_udp_packet tx_pkts[2] = {
      {p0, 2, 0, bu1_addr},
      {p1, 3, 0, bu1_addr},
  };
  size_t batch_sent = 0;
  assert(zeno_runtime_net_socket_send_batch(bu0, tx_pkts, 2, &batch_sent) == ZENO_RUNTIME_HOST_OK);
  assert(batch_sent == 2);
  assert(zeno_runtime_net_socket_wait_ready(bu1, 0, 2000000000ULL) == ZENO_RUNTIME_HOST_OK);
  uint8_t r0[16]{};
  uint8_t r1[16]{};
  zeno_runtime_udp_packet rx_pkts[2] = {
      {r0, sizeof(r0), 0, {}},
      {r1, sizeof(r1), 0, {}},
  };
  size_t batch_recv = 0;
  assert(zeno_runtime_net_socket_recv_batch(bu1, rx_pkts, 2, &batch_recv) == ZENO_RUNTIME_HOST_OK);
  assert(batch_recv >= 1);
  assert(rx_pkts[0].transferred == 2);
  zeno_runtime_net_socket_release(bu0);
  zeno_runtime_net_socket_release(bu1);

  auto *inline_sched = zeno_runtime_task_scheduler_create_single_thread(1);
  assert(inline_sched != nullptr);
  TimerCtx tctx_inline{};
  auto *itask = zeno_runtime_task_spawn(inline_sched, timer_wait_task, &tctx_inline);
  assert(itask != nullptr);
  assert(zeno_runtime_task_wait(itask) == 0);
  assert(tctx_inline.fires.load() == 1);
  zeno_runtime_task_timer_release(tctx_inline.timer);
  zeno_runtime_task_release(itask);
  zeno_runtime_task_scheduler_release(inline_sched);

  zeno_runtime_net_metrics metrics{};
  zeno_runtime_net_metrics_snapshot(&metrics);
  assert(metrics.timer_pool_hits + metrics.timer_pool_misses >= 1);

  zeno_runtime_task_scheduler_release(sched);
  return 0;
}
