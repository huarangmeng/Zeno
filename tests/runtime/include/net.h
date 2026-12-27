#ifndef ZENO_RUNTIME_NET_H
#define ZENO_RUNTIME_NET_H

#include "host_os.h"
#include "zeno_runtime.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct zeno_runtime_net_socket zeno_runtime_net_socket;

typedef struct zeno_runtime_net_addr {
  uint16_t family;
  uint16_t port;
  uint32_t flow_info;
  uint32_t scope_id;
  uint8_t addr[16];
} zeno_runtime_net_addr;

typedef struct zeno_runtime_io_vec {
  const uint8_t *data;
  size_t length;
} zeno_runtime_io_vec;

typedef struct zeno_runtime_dns_addr_list {
  zeno_runtime_net_addr *addrs;
  size_t count;
} zeno_runtime_dns_addr_list;

typedef struct zeno_runtime_udp_packet {
  uint8_t *data;
  size_t len;
  size_t transferred;
  zeno_runtime_net_addr addr;
} zeno_runtime_udp_packet;

typedef struct zeno_runtime_net_metrics {
  uint64_t active_sockets;
  uint64_t reactor_shards;
  uint64_t poll_batches;
  uint64_t events_dispatched;
  uint64_t active_timers;
  uint64_t timer_pool_hits;
  uint64_t timer_pool_misses;
} zeno_runtime_net_metrics;

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_create(
    uint32_t family, uint32_t kind, zeno_runtime_net_socket **out_socket)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketCreate");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_create_unix(
    uint32_t kind, zeno_runtime_net_socket **out_socket)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketCreateUnix");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_pair(
    zeno_runtime_net_socket **out_first, zeno_runtime_net_socket **out_second)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketPair");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_pair_dgram(
    zeno_runtime_net_socket **out_first, zeno_runtime_net_socket **out_second)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketPairDgram");

ZENO_RUNTIME_API void zeno_runtime_net_socket_retain(zeno_runtime_net_socket *socket)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketRetain");

ZENO_RUNTIME_API void zeno_runtime_net_socket_release(zeno_runtime_net_socket *socket)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketRelease");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_close(zeno_runtime_net_socket *socket)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketClose");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_bind(
    zeno_runtime_net_socket *socket, const zeno_runtime_net_addr *addr)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketBind");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_listen(
    zeno_runtime_net_socket *socket, uint32_t backlog)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketListen");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_accept(
    zeno_runtime_net_socket *socket,
    zeno_runtime_net_socket **out_client,
    zeno_runtime_net_addr *out_addr)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketAccept");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_connect(
    zeno_runtime_net_socket *socket, const zeno_runtime_net_addr *addr)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketConnect");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_shutdown(
    zeno_runtime_net_socket *socket, int32_t how)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketShutdown");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_read(
    zeno_runtime_net_socket *socket, uint8_t *buf, size_t len, uint32_t flags, size_t *out_read)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketRead");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_write(
    zeno_runtime_net_socket *socket, const uint8_t *data, size_t len, size_t *out_written)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketWrite");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_write_vectored(
    zeno_runtime_net_socket *socket,
    const zeno_runtime_io_vec *iov,
    size_t iov_count,
    size_t *out_written)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketWriteVectored");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_recv_from(
    zeno_runtime_net_socket *socket,
    uint8_t *buf,
    size_t len,
    uint32_t flags,
    size_t *out_read,
    zeno_runtime_net_addr *out_addr)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketRecvFrom");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_send_to(
    zeno_runtime_net_socket *socket,
    const uint8_t *data,
    size_t len,
    const zeno_runtime_net_addr *target,
    size_t *out_written)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketSendTo");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_local_addr(
    zeno_runtime_net_socket *socket, zeno_runtime_net_addr *out_addr)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketLocalAddr");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_peer_addr(
    zeno_runtime_net_socket *socket, zeno_runtime_net_addr *out_addr)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketPeerAddr");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_unix_bind(
    zeno_runtime_net_socket *socket, const uint8_t *path_ptr, size_t path_len)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketUnixBind");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_unix_connect(
    zeno_runtime_net_socket *socket, const uint8_t *path_ptr, size_t path_len)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketUnixConnect");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_unix_accept(
    zeno_runtime_net_socket *socket, zeno_runtime_net_socket **out_client)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketUnixAccept");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_unix_local_addr(
    zeno_runtime_net_socket *socket, zeno_runtime_host_buffer *out_path)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketUnixLocalAddr");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_unix_peer_addr(
    zeno_runtime_net_socket *socket, zeno_runtime_host_buffer *out_path)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketUnixPeerAddr");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_set_option(
    zeno_runtime_net_socket *socket, int32_t option_id, int64_t value)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketSetOption");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_get_option(
    zeno_runtime_net_socket *socket, int32_t option_id, int64_t *out_value)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketGetOption");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_take_error(
    zeno_runtime_net_socket *socket, int32_t *out_status)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketTakeError");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_join_multicast_v4(
    zeno_runtime_net_socket *socket, const uint8_t *multi_addr, const uint8_t *iface_addr)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketJoinMulticastV4");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_leave_multicast_v4(
    zeno_runtime_net_socket *socket, const uint8_t *multi_addr, const uint8_t *iface_addr)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketLeaveMulticastV4");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_join_multicast_v6(
    zeno_runtime_net_socket *socket, const uint8_t *multi_addr, uint32_t iface_index)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketJoinMulticastV6");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_leave_multicast_v6(
    zeno_runtime_net_socket *socket, const uint8_t *multi_addr, uint32_t iface_index)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketLeaveMulticastV6");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_wait_ready(
    zeno_runtime_net_socket *socket, int32_t for_write, uint64_t timeout_nanos)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketWaitReady");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_poll_read(
    zeno_runtime_net_socket *socket,
    uint8_t *buf,
    size_t len,
    uint32_t flags,
    uint64_t waker_token,
    size_t *out_read)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketPollRead");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_poll_write(
    zeno_runtime_net_socket *socket,
    const uint8_t *data,
    size_t len,
    uint64_t waker_token,
    size_t *out_written)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketPollWrite");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_poll_write_vectored(
    zeno_runtime_net_socket *socket,
    const zeno_runtime_io_vec *iov,
    size_t iov_count,
    uint64_t waker_token,
    size_t *out_written)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketPollWriteVectored");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_poll_accept(
    zeno_runtime_net_socket *socket,
    uint64_t waker_token,
    zeno_runtime_net_socket **out_client,
    zeno_runtime_net_addr *out_addr)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketPollAccept");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_poll_unix_accept(
    zeno_runtime_net_socket *socket,
    uint64_t waker_token,
    zeno_runtime_net_socket **out_client)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketPollUnixAccept");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_poll_connect(
    zeno_runtime_net_socket *socket,
    const zeno_runtime_net_addr *addr,
    uint64_t *phase,
    uint64_t waker_token)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketPollConnect");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_poll_recv_from(
    zeno_runtime_net_socket *socket,
    uint8_t *buf,
    size_t len,
    uint32_t flags,
    uint64_t waker_token,
    size_t *out_read,
    zeno_runtime_net_addr *out_addr)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketPollRecvFrom");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_poll_send_to(
    zeno_runtime_net_socket *socket,
    const uint8_t *data,
    size_t len,
    const zeno_runtime_net_addr *target,
    uint64_t waker_token,
    size_t *out_written)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketPollSendTo");

ZENO_RUNTIME_API void zeno_runtime_net_socket_cancel_op(
    zeno_runtime_net_socket *socket, int32_t is_write)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketCancelOp");

ZENO_RUNTIME_API int32_t zeno_runtime_net_resolve_host(
    const uint8_t *host_ptr,
    size_t host_len,
    uint16_t port,
    zeno_runtime_dns_addr_list *out_list)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.resolveHost");

ZENO_RUNTIME_API void zeno_runtime_net_dns_list_free(
    zeno_runtime_dns_addr_list *list)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.dnsListFree");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_unix_send_to(
    zeno_runtime_net_socket *socket,
    const uint8_t *data,
    size_t len,
    const uint8_t *path_ptr,
    size_t path_len,
    size_t *out_written)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketUnixSendTo");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_unix_recv_from(
    zeno_runtime_net_socket *socket,
    uint8_t *buf,
    size_t len,
    uint32_t flags,
    size_t *out_read,
    zeno_runtime_host_buffer *out_path)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketUnixRecvFrom");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_set_keepalive_config(
    zeno_runtime_net_socket *socket,
    uint32_t idle_secs,
    uint32_t interval_secs,
    uint32_t retries)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketSetKeepaliveConfig");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_send_file(
    zeno_runtime_net_socket *socket,
    void *runtime_file,
    uint64_t offset,
    size_t length,
    size_t *out_sent)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketSendFile");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_recv_batch(
    zeno_runtime_net_socket *socket,
    zeno_runtime_udp_packet *packets,
    size_t count,
    size_t *out_received)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketRecvBatch");

ZENO_RUNTIME_API int32_t zeno_runtime_net_socket_send_batch(
    zeno_runtime_net_socket *socket,
    zeno_runtime_udp_packet *packets,
    size_t count,
    size_t *out_sent)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.socketSendBatch");

ZENO_RUNTIME_API void zeno_runtime_net_metrics_snapshot(
    zeno_runtime_net_metrics *out_metrics)
    ZENO_RUNTIME_NOEXCEPT ZENO_RUNTIME_ASM("runtime.net.metricsSnapshot");

#ifdef __cplusplus
}
#endif

#endif
