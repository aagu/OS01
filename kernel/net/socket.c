// kernel/net/socket.c — BSD socket implementation backed by lwIP netconn
#include <net/socket.h>
#include <uapi/sockaddr.h>
#include <net/net.h>
#include <net/lwip.h>
#include <fs/file.h>
#include <sched/task.h>
#include <sched/signal.h>
#include <memory/slab.h>   // kmalloc, kfree
#include <fs/poll.h>
#include <sync/wait.h>   // wait_queue_wake_all
#include <kernel.h>        // container_of
#include <memory/uaccess.h> // copy_to_user_ft, copy_from_user_ft (Cat C — Task 8)
#include <string.h>
#include <errno.h>
#ifndef OS01_HOST_TEST
#include "lwip/netif.h"
#include "lwip/api.h"       // netconn, netbuf, NETCONN_TCP/UDP
#include "lwip/netbuf.h"   // netbuf_fromaddr, netbuf_fromport
#include "lwip/ip_addr.h"   // ip4_addr_set_u32
#endif

static int lwip_err_to_errno(err_t err, int connecting)
{
    if (err == ERR_OK) return 0;
#ifdef ERR_RST
    if (err == ERR_RST) return connecting ? ECONNREFUSED : ECONNRESET;
#endif
#ifdef ERR_TIMEOUT
    if (err == ERR_TIMEOUT) return ETIMEDOUT;
#endif
#ifdef ERR_ABRT
    if (err == ERR_ABRT) return connecting ? ECONNABORTED : ECONNRESET;
#endif
#ifdef ERR_CLSD
    if (err == ERR_CLSD) return ECONNRESET;
#endif
#ifdef ERR_CONN
    if (err == ERR_CONN) return ENOTCONN;
#endif
#ifdef ERR_RTE
    if (err == ERR_RTE) return ENETUNREACH;
#endif
#ifdef ERR_MEM
    if (err == ERR_MEM) return ENOMEM;
#endif
#ifdef ERR_ALREADY
    if (err == ERR_ALREADY) return EALREADY;
#endif
#ifdef ERR_ISCONN
    if (err == ERR_ISCONN) return EISCONN;
#endif
    return connecting ? ECONNREFUSED : EIO;
}

// ── netconn event callback ─────────────────────────────────────
// lwIP invokes this when a netconn event occurs (data arrived,
// send space freed, error).  We use RCVPLUS to set rx_pending and
// wake poll waiters so poll(POLLIN) on a CONNECTED socket works.
static void socket_netconn_cb(struct netconn *conn, enum netconn_evt evt, u16_t len)
{
    (void)conn; (void)len;
    if (evt != NETCONN_EVT_RCVPLUS && evt != NETCONN_EVT_RCVMINUS &&
        evt != NETCONN_EVT_ERROR && evt != NETCONN_EVT_SENDPLUS)
        return;

    // Find the socket owning this conn via callback_arg (set in
    // socket_alloc / do_accept with netconn_set_callback_arg).
    // Newly accepted netconns start with callback_arg.socket = -1 (low 32 bits
    // set, upper 32 bits 0 on 64-bit) until do_accept binds a socket_t*.
    // Data arriving before do_accept finishes fires this callback early: track
    // early RCVPLUS count in callback_arg.socket (same pattern as lwIP sockets.c).
    void *arg = netconn_get_callback_arg(conn);
#ifndef OS01_HOST_TEST
    if (!arg || (((uintptr_t)arg & ~0xFFFFFFFFULL) == 0)) {
        if (arg && evt == NETCONN_EVT_RCVPLUS && conn->callback_arg.socket < 0)
            conn->callback_arg.socket--;
        return;
    }
#else
    if (!arg) return;
#endif
    socket_t *s = (socket_t *)arg;

    err_t nerr = ERR_OK;
#ifndef OS01_HOST_TEST
    if (evt == NETCONN_EVT_ERROR)
        nerr = netconn_err(conn);
#endif

    uint64_t flags = spin_lock_irqsave(&s->lock);
    if (evt == NETCONN_EVT_RCVPLUS) {
        s->rx_pending++;
    } else if (evt == NETCONN_EVT_RCVMINUS && s->rx_pending > 0) {
        s->rx_pending--;
    } else if (evt == NETCONN_EVT_ERROR) {
        int was_connecting = (s->state == SOCK_CONNECTING);
        int mapped = lwip_err_to_errno(nerr, was_connecting);
        if (was_connecting) {
            s->so_error = mapped ? mapped : ECONNREFUSED;
            s->state = SOCK_CLOSED;
        } else {
            if (mapped != 0)
                s->so_error = mapped;
            s->rx_pending = 1;
        }
    } else if (evt == NETCONN_EVT_SENDPLUS && s->state == SOCK_CONNECTING) {
        s->so_error = 0;
        s->state = SOCK_CONNECTED;
    }

    // Wake all poll waiters (same pattern as pipe_wake_readers).
    while (!list_is_empty(&s->poll_list)) {
        list_t *node = s->poll_list.next;
        list_del_init(node);
        poll_wait_entry_t *e = container_of(node, poll_wait_entry_t, node);
        wait_queue_wake_all(e->poll_wq);
    }
    spin_unlock_irqrestore(&s->lock, flags);
}

// ── Socket allocation ──────────────────────────────────────────

socket_t *socket_alloc(int domain, int type, int protocol)
{
    enum netconn_type nc_type;
    switch (type) {
    case SOCK_STREAM: nc_type = NETCONN_TCP; break;
    case SOCK_DGRAM:  nc_type = NETCONN_UDP; break;
    default: return NULL;
    }

    struct netconn *conn = netconn_new_with_proto_and_callback(nc_type,
        (u8_t)protocol, socket_netconn_cb);
    if (!conn) return NULL;

    socket_t *s = (socket_t *)kmalloc(sizeof(socket_t));
    if (!s) { netconn_delete(conn); return NULL; }

    s->conn     = conn;
    s->domain   = domain;
    s->type     = type;
    s->protocol = protocol;
    s->state    = SOCK_UNCONNECTED;
    s->bound    = 0;
    s->nonblock = 0;
    s->so_error = 0;
    s->rx_pending = 0;
    s->rx_nb = NULL;
    s->rx_off = 0;
    netconn_set_callback_arg(conn, s);
    spin_init(&s->lock);
    list_init(&s->poll_list);

    return s;
}

void socket_free(socket_t *s)
{
    if (!s) return;
    if (s->rx_nb) netbuf_delete((struct netbuf *)s->rx_nb);
    if (s->conn) {
        netconn_set_callback_arg((struct netconn *)s->conn, NULL);
        netconn_delete((struct netconn *)s->conn);
    }
    kfree(s);
}

// ── FD → socket lookup ─────────────────────────────────────────

socket_t *socket_get(int fd)
{
    if (fd < 0 || fd >= NOFILE || !current || !current->files)
        return NULL;
    file_t *f = current->files->fd[fd];
    if (!f || f->type != FD_SOCKET || !f->sock)
        return NULL;
    return f->sock;
}

// ── SYS_socket — create a socket ───────────────────────────────

int64_t do_socket(int domain, int type, int protocol)
{
    /* This entry backs IPv4 only.  Refuse other domains before the
     * readiness probe so the answer never depends on NIC state. */
    if (domain != AF_INET)
        return -EAFNOSUPPORT;

    /* Task 10 (phase C) readiness guard: refuse early if the stack is
     * not ONLINE.  Returns -ENETDOWN (not -ENOMEM) so callers can
     * distinguish "no network" from genuine OOM.  Only ONLINE means
     * tcpip core is confirmed AND at least one adapter is bound. */
    if (!net_service_ready()) {
        return -ENETDOWN;
    }

    bool nonblock = (type & SOCK_NONBLOCK) != 0;
    int base_type = type & ~(SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (base_type != SOCK_STREAM && base_type != SOCK_DGRAM) {
        return -ESOCKTNOSUPPORT;
    }

    socket_t *s = socket_alloc(domain, base_type, protocol);
    if (!s) return -ENOMEM;
    socket_set_nonblocking(s, nonblock ? 1 : 0);

    file_t *f = file_alloc();
    if (!f) { socket_free(s); return -ENOMEM; }
    f->type = FD_SOCKET;
    f->sock = s;
    f->flags = O_RDWR | (nonblock ? O_NONBLOCK : 0);

    int fd = fd_alloc(current->files, f);
    if (fd < 0) {
        // Install refused: the caller keeps its file reference and
        // releases it here (fd_alloc took nothing).
        f->sock = NULL;
        file_free(f);
        socket_free(s);
        return fd;   // real errno (-EMFILE)
    }
    return fd;
}

// ── SYS_connect — connect to remote address ──────────────────

int64_t do_connect(int fd, uint32_t ip, uint16_t port)
{
    socket_t *s = socket_get(fd);
    if (!s) return -EBADF;

    ip_addr_t addr;
    ip4_addr_set_u32(&addr, ip);
    if (signal_wait_should_abort(current)) return -EINTR;

    uint64_t flags = spin_lock_irqsave(&s->lock);
    int prev_state = s->state;
    if (s->type == SOCK_STREAM) {
        if (prev_state == SOCK_CONNECTED) {
            spin_unlock_irqrestore(&s->lock, flags);
            return -EISCONN;
        }
        if (prev_state == SOCK_CONNECTING) {
            spin_unlock_irqrestore(&s->lock, flags);
            return -EALREADY;
        }
        if (s->nonblock) {
            s->state = SOCK_CONNECTING;
            s->so_error = 0;
        }
    }
    spin_unlock_irqrestore(&s->lock, flags);

    err_t err = netconn_connect((struct netconn *)s->conn, &addr, port);
    if (signal_wait_should_abort(current)) return -EINTR;
    if (err == ERR_OK) {
        flags = spin_lock_irqsave(&s->lock);
        s->state = SOCK_CONNECTED;
        s->so_error = 0;
        spin_unlock_irqrestore(&s->lock, flags);
        return 0;
    }
#if defined(OS01_HOST_TEST)
    if (err == ERR_WOULDBLOCK) {
#else
    if (err == ERR_INPROGRESS || err == ERR_WOULDBLOCK) {
#endif
        if (s->nonblock) {
            // Do not overwrite s->state: tcpip_thread may already have
            // transitioned it to SOCK_CONNECTED or SOCK_CLOSED via callback.
            return -EINPROGRESS;
        }
        flags = spin_lock_irqsave(&s->lock);
        if (s->state == SOCK_CONNECTING)
            s->state = SOCK_UNCONNECTED;
        spin_unlock_irqrestore(&s->lock, flags);
        return -ECONNREFUSED;
    }
    flags = spin_lock_irqsave(&s->lock);
    if (s->state == SOCK_CONNECTING)
        s->state = SOCK_UNCONNECTED;
    spin_unlock_irqrestore(&s->lock, flags);
    return -lwip_err_to_errno(err, 1);
}

// ── SYS_sendto — send data (and optionally specify dest) ─────
//
// Task 8 (Cat C): the user buffer is staged into kernel bounce
// memory before any lwIP call sees it.  lwIP must never dereference
// user memory.  We use a 16 KiB chunk (matches fd_write's TX
// bounce) so we keep memory bounded while letting netconn_write_partly
// do the segmentation.

int64_t do_sendto(int fd, const void *buf, uint64_t len, int flags,
                  uint32_t ip, uint16_t port)
{
    socket_t *s = socket_get(fd);
    if (!s) return -EBADF;
    (void)flags;

    if (s->type == SOCK_STREAM) {
        // TCP: chunked bounce → netconn_write_partly.  lwIP
        // touches ONLY kernel memory; user ptr never escapes.
        (void)ip; (void)port;
        if (signal_wait_should_abort(current)) return -EINTR;

        uint8_t *kbuf = kmalloc(16 * 1024);
        if (!kbuf) return -ENOMEM;

        uint64_t committed = 0;
        int64_t ret = 0;
        while (committed < len) {
            uint64_t remaining = len - committed;
            uint64_t chunk = remaining < (16 * 1024)
                             ? remaining : (16 * 1024);

            ssize_t rc = copy_from_user_ft(
                kbuf, (const uint8_t *)buf + committed, (size_t)chunk);
            if (rc < 0) {
                if (committed == 0) ret = -EFAULT;
                else ret = (int64_t)committed;
                break;
            }
            size_t written = 0;
            err_t err = netconn_write_partly(
                (struct netconn *)s->conn, kbuf, (size_t)chunk,
                NETCONN_COPY, &written);
            if (err != ERR_OK) {
                if (committed == 0) {
                    if (err == ERR_WOULDBLOCK) ret = -EAGAIN;
                    else if (err == ERR_OS01_INTERRUPTED) ret = -EINTR;
                    else ret = -EIO;
                } else {
                    ret = (int64_t)committed;
                }
                break;
            }
            committed += written;
            if (written < chunk) break;
            if (signal_wait_should_abort(current)) {
                ret = (committed == 0) ? -EINTR : (int64_t)committed;
                break;
            }
        }
        kfree(kbuf);
        if (ret < 0) return ret;
        return (int64_t)committed;
    } else {
        // UDP: stage user→kernel, build netbuf, hand to lwIP.
        // netbuf_alloc + memcpy(payload, kbuf, len) — kbuf is
        // kernel memory, never user.
        if (len > UINT16_MAX) return -EMSGSIZE;
        struct netbuf *nb = netbuf_new();
        if (!nb) return -ENOMEM;
        void *payload = netbuf_alloc(nb, (u16_t)len);
        if (!payload) { netbuf_delete(nb); return -ENOMEM; }

        ssize_t rc = copy_from_user_ft(payload, buf, (size_t)len);
        if (rc < 0) {
            netbuf_delete(nb);
            return -EFAULT;
        }

        ip_addr_t addr;
        ip4_addr_set_u32(&addr, ip);
        err_t err = netconn_sendto((struct netconn *)s->conn, nb, &addr, port);
        log_info("sock: sendto err=%d port=%u dst=%u\n", (int)err, port, ip);
        netbuf_delete(nb);
        if (err != ERR_OK) {
            // ERR_RTE: no route / netif down.  ERR_MEM: pbuf/mbox full.
            // Surface the failure instead of pretending success.
            return (err == ERR_MEM) ? -ENOMEM : -ENETUNREACH;
        }
        return (int64_t)len;
    }
}

// ── SYS_recvfrom — receive data (and optionally get source) ──
//
// Task 8 (Cat C): copy_to_user_ft before netbuf_delete.  Per
// Task 6 review carry-over: do_recvfrom must only commit
// rx_off/netbuf AFTER the user copy succeeds.  We do not have
// do_recvfrom's own rx_nb caching; on _ft fault we netbuf_delete
// (one-shot netbuf, can't safely cache without state inflation)
// and return -EFAULT.  POSIX recv on bad user ptr is a documented
// loss; the brief acknowledges this trade-off ("rx_off/netbuf 原样
// 保留可重试" applies to fd_read's rx_nb caching, not do_recvfrom).
int64_t do_recvfrom(int fd, void *buf, uint64_t len, int flags,
                    uint32_t *out_ip, uint16_t *out_port)
{
    socket_t *s = socket_get(fd);
    if (!s) return -EBADF;
    (void)flags;

    if (s->type == SOCK_STREAM && s->rx_nb) {
        struct netbuf *nb = (struct netbuf *)s->rx_nb;
        void *data;
        u16_t data_len;
        netbuf_data(nb, &data, &data_len);
        u16_t avail = (data_len > (u16_t)s->rx_off)
                      ? (u16_t)(data_len - s->rx_off) : 0;
        size_t copy = (avail < len) ? avail : (size_t)len;
        if (copy > 0) {
            ssize_t rc = copy_to_user_ft(
                buf, (uint8_t *)data + s->rx_off, copy);
            if (rc < 0) {
                return rc;
            }
            s->rx_off += (int)copy;
            if (s->rx_off >= data_len) {
                s->rx_off = 0;
                if (netbuf_next(nb) < 0) {
                    netbuf_delete(nb);
                    s->rx_nb = NULL;
                }
            }
        }
        if (out_ip) {
            ip_addr_t *addr = netbuf_fromaddr(nb);
            *out_ip = ip4_addr_get_u32(addr);
        }
        if (out_port) {
            *out_port = netbuf_fromport(nb);
        }
        if (copy > 0) return (int64_t)copy;
        return -EAGAIN;
    }

    struct netbuf *nb;
    err_t err = netconn_recv((struct netconn *)s->conn, &nb);
    if (err != ERR_OK) {
        if (err == ERR_OS01_INTERRUPTED) return -EINTR;
        if (err == ERR_CLSD) {
            // Peer closed: readable-but-EOF.  Keep rx_pending set so
            // poll(POLLIN) returns and read() surfaces 0 (EOF).
            return 0;
        }
        if (err == ERR_WOULDBLOCK) return -EAGAIN;
        if (err == ERR_TIMEOUT) return -ETIMEDOUT;
        return -EIO;
    }

    void *data;
    u16_t data_len;
    netbuf_data(nb, &data, &data_len);
    size_t copy = (data_len < len) ? data_len : (size_t)len;

    if (copy > 0) {
        // Task 8: _ft before commit.  Fault → drop nb, -EFAULT.
        ssize_t rc = copy_to_user_ft(buf, data, copy);
        if (rc < 0) {
            netbuf_delete(nb);
            return rc;
        }
    }

    // Fill in source address if requested
    if (out_ip) {
        ip_addr_t *addr = netbuf_fromaddr(nb);
        *out_ip = ip4_addr_get_u32(addr);
    }
    if (out_port) {
        *out_port = netbuf_fromport(nb);
    }

    if (s->type == SOCK_STREAM) {
        if (copy < data_len) {
            s->rx_nb = nb;
            s->rx_off = (int)copy;
        } else if (netbuf_next(nb) >= 0) {
            s->rx_nb = nb;
            s->rx_off = 0;
        } else {
            netbuf_delete(nb);
        }
    } else {
        netbuf_delete(nb);
    }

    return (int64_t)copy;
}

// ── SYS_bind — bind to local address ─────────────────────────

int64_t do_bind(int fd, uint32_t ip, uint16_t port)
{
    socket_t *s = socket_get(fd);
    if (!s) return -EBADF;

    ip_addr_t addr;
    ip4_addr_set_u32(&addr, ip);
    err_t err = netconn_bind((struct netconn *)s->conn, &addr, port);
    if (err == ERR_OK) {
        s->bound = 1;
        return 0;
    }
    return -EADDRINUSE;
}

// ── SYS_listen — mark socket as listening ────────────────────

int64_t do_listen(int fd, int backlog)
{
    socket_t *s = socket_get(fd);
    if (!s) return -EBADF;
    if (!s->bound) return -EINVAL;

    struct netconn *conn = (struct netconn *)s->conn;
    err_t err = netconn_listen_with_backlog(conn, (u8_t)backlog);
    if (err == ERR_OK) {
        s->state = SOCK_LISTENING;
        return 0;
    }
    return -EIO;
}

// ── SYS_accept — accept incoming connection ──────────────────

int64_t do_accept(int fd, uint32_t *out_ip, uint16_t *out_port)
{
    socket_t *listen_sock = socket_get(fd);
    if (!listen_sock) return -EBADF;
    if (listen_sock->state != SOCK_LISTENING) return -EINVAL;

    struct netconn *new_conn;
    err_t err = netconn_accept((struct netconn *)listen_sock->conn, &new_conn);
    if (err != ERR_OK) {
        if (err == ERR_OS01_INTERRUPTED) return -EINTR;
        if (err == ERR_WOULDBLOCK) return -EAGAIN;
        if (err == ERR_TIMEOUT) return -ETIMEDOUT;
        return -EIO;
    }

    if (out_ip || out_port) {
        ip_addr_t peer_addr;
        u16_t peer_port = 0;
        if (netconn_getaddr(new_conn, &peer_addr, &peer_port, 0) == ERR_OK) {
            if (out_ip) *out_ip = ip4_addr_get_u32(&peer_addr);
            if (out_port) *out_port = peer_port;
        } else {
            if (out_ip) *out_ip = 0;
            if (out_port) *out_port = 0;
        }
    }

    // Create new socket + fd for the accepted connection
    socket_t *new_sock = (socket_t *)kmalloc(sizeof(socket_t));
    if (!new_sock) { netconn_delete(new_conn); return -ENOMEM; }
    new_sock->conn     = new_conn;
    new_sock->domain   = listen_sock->domain;
    new_sock->type     = listen_sock->type;
    new_sock->protocol = listen_sock->protocol;
    new_sock->state    = SOCK_CONNECTED;
    new_sock->bound    = 0;
    new_sock->nonblock = 0;
    new_sock->so_error = 0;
    new_sock->rx_pending = 0;
    new_sock->rx_nb = NULL;
    new_sock->rx_off = 0;
    spin_init(&new_sock->lock);
    list_init(&new_sock->poll_list);
    {
        uint64_t irq_flags = spin_lock_irqsave(&new_sock->lock);
        int early_rx = 0;
#ifndef OS01_HOST_TEST
        void *cur_arg = netconn_get_callback_arg(new_conn);
        if (cur_arg && (((uintptr_t)cur_arg & ~0xFFFFFFFFULL) == 0) &&
            new_conn->callback_arg.socket < -1) {
            early_rx = -1 - new_conn->callback_arg.socket;
        }
#endif
        new_sock->rx_pending = (uint32_t)early_rx;
        netconn_set_callback_arg(new_conn, new_sock);
        spin_unlock_irqrestore(&new_sock->lock, irq_flags);
    }

    file_t *new_f = file_alloc();
    if (!new_f) { socket_free(new_sock); return -ENOMEM; }
    new_f->type  = FD_SOCKET;
    new_f->sock  = new_sock;
    new_f->flags = O_RDWR;

    int new_fd = fd_alloc(current->files, new_f);
    if (new_fd < 0) {
        // Install refused: the caller keeps its file reference and
        // releases it here (fd_alloc took nothing).  file_free()
        // releases the accepted socket with it.
        file_free(new_f);
        return new_fd;   // real errno (-EMFILE)
    }
    return new_fd;
}


// ── SYS_getsockname ──

int64_t do_getsockname(int fd, void *addr_ptr, uint32_t *addrlen_ptr)
{
    socket_t *s = socket_get(fd);
    if (!s) return -EBADF;

    ip_addr_t lwip_addr;
    u16_t port;
    err_t err = netconn_getaddr((struct netconn *)s->conn, &lwip_addr, &port, 1);
    if (err != ERR_OK)
        return -EADDRNOTAVAIL;

    uint32_t usr_addrlen = *addrlen_ptr;
    if (usr_addrlen < sizeof(struct sockaddr_in))
        return -EINVAL;

    // If socket not bound, fall back to the netif DHCP address.
    // Task 10: prefer the netconn's actual non-zero IP; only fall back
    // to the default interface IP when the netconn returns 0.
    uint32_t ip = ip4_addr_get_u32(&lwip_addr);
    if (ip == 0) {
        ip = net_default_ipv4();
    }

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = os01_htons(port);
    sin.sin_addr = ip;
    memcpy(addr_ptr, &sin, sizeof(sin));
    *addrlen_ptr = sizeof(sin);
    return 0;
}

// ── SYS_getpeername ──

int64_t do_getpeername(int fd, void *addr_ptr, uint32_t *addrlen_ptr)
{
    socket_t *s = socket_get(fd);
    if (!s) return -EBADF;
    if (!s->conn) return -ENOTCONN;

    ip_addr_t lwip_addr;
    u16_t port = 0;
    err_t err = netconn_getaddr((struct netconn *)s->conn, &lwip_addr, &port, 0);
    if (err != ERR_OK)
        return -ENOTCONN;

    uint32_t usr_addrlen = *addrlen_ptr;
    if (usr_addrlen < sizeof(struct sockaddr_in))
        return -EINVAL;

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = os01_htons(port);
    sin.sin_addr = ip4_addr_get_u32(&lwip_addr);
    memcpy(addr_ptr, &sin, sizeof(sin));
    *addrlen_ptr = sizeof(sin);
    return 0;
}

void socket_set_nonblocking(socket_t *s, int nonblock)
{
    if (!s || !s->conn) return;
    s->nonblock = nonblock ? 1 : 0;
    netconn_set_nonblocking((struct netconn *)s->conn, nonblock ? 1 : 0);
}

// ── SYS_setsockopt / SYS_getsockopt — minimal stubs ────────────

int64_t do_setsockopt(int fd, int level, int optname,
                      const void *optval, uint64_t optlen)
{
    socket_t *s = socket_get(fd);
    if (!s) return -EBADF;
    // SO_REUSEADDR is a no-op — sufficient for wget
    (void)level; (void)optname; (void)optval; (void)optlen;
    return 0;
}

int64_t do_getsockopt(int fd, int level, int optname,
                      void *optval, uint32_t *optlen)
{
    socket_t *s = socket_get(fd);
    if (!s) return -EBADF;
    if (!optval || !optlen) return -EFAULT;

    if (level == SOL_SOCKET && optname == SO_ERROR) {
        if (*optlen < sizeof(int))
            return -EINVAL;
        int err = 0;
        uint64_t flags = spin_lock_irqsave(&s->lock);
        err = s->so_error;
        s->so_error = 0;
        int connecting = (s->state == SOCK_CONNECTING);
        spin_unlock_irqrestore(&s->lock, flags);
#ifndef OS01_HOST_TEST
        if (err == 0 && s->conn) {
            err = lwip_err_to_errno(netconn_err((struct netconn *)s->conn),
                                    connecting);
        }
#else
        (void)connecting;
#endif
        memcpy(optval, &err, sizeof(err));
        *optlen = (uint32_t)sizeof(err);
        return 0;
    }
    return -ENOPROTOOPT;
}

// ── SYS_shutdown — half-close the connection ─────────────────
// how: 0 = SHUT_RD, 1 = SHUT_WR, 2 = SHUT_RDWR.  busybox wget calls
// shutdown(fd, SHUT_WR) after sending the request so the server sees
// EOF on its read side and responds.  lwIP's netconn_shutdown sends
// a FIN for shut_tx on TCP.

int64_t do_shutdown(int fd, int how)
{
    socket_t *s = socket_get(fd);
    if (!s) return -EBADF;
    if (!s->conn) return -ENOTCONN;
    u8_t shut_rx = (how == 0 || how == 2) ? 1 : 0;
    u8_t shut_tx = (how == 1 || how == 2) ? 1 : 0;
    err_t err = netconn_shutdown((struct netconn *)s->conn, shut_rx, shut_tx);
    if (err == ERR_OK) return 0;
    return -EIO;
}

// ── SYS_getifaddr — return netif IPv4 address ────────────────

int64_t do_getifaddr(void)
{
    /* Task 10: surface goes through net_default_ipv4() so the readiness
     * state is consulted internally and unpublished adapters are not
     * read.  Returns 0 when the stack is OFF/STARTING/FAILED or no
     * interface is bound. */
    return (int64_t)net_default_ipv4();
}
