/* OS01 Dropbear Phase 1 configuration (x86_64 primary, aarch64 compatible). */
#ifndef OS01_DROPBEAR_LOCALOPTIONS_H
#define OS01_DROPBEAR_LOCALOPTIONS_H

#define DROPBEAR_DEFPORT "22"
#define DROPBEAR_DEFADDRESS "0.0.0.0"

/* Minimize binary size and disable features unsupported on OS01 Phase 1. */
#define DROPBEAR_SMALL_CODE 1
#define DROPBEAR_REEXEC 0
#define DROPBEAR_SVR_MULTIUSER 1
#define DROPBEAR_SVR_DROP_PRIVS 0

/* Authentication: Ed25519 public key only (no password/PAM/shadow). */
#define DROPBEAR_SVR_PUBKEY_AUTH 1
#define DROPBEAR_SVR_PASSWORD_AUTH 0
#define DROPBEAR_SVR_PAM_AUTH 0
#define DROPBEAR_SVR_PUBKEY_OPTIONS 0

/* Disable forwarding, X11, agent, SFTP, DNS lookup, and MOTD. */
#define DROPBEAR_X11FWD 0
#define DROPBEAR_SVR_LOCALTCPFWD 0
#define DROPBEAR_SVR_REMOTETCPFWD 0
#define DROPBEAR_SVR_LOCALSTREAMFWD 0
#define DROPBEAR_SVR_REMOTESTREAMFWD 0
#define DROPBEAR_SVR_AGENTFWD 0
#define DROPBEAR_SFTPSERVER 0
#define DO_HOST_LOOKUP 0
#define DO_MOTD 0

/* Modern fast crypto suite (portable C, fast on QEMU without HW crypto). */
#define DROPBEAR_ED25519 1
#define DROPBEAR_CURVE25519 1
#define DROPBEAR_CHACHA20POLY1305 1
#define DROPBEAR_AES128 1
#define DROPBEAR_AES256 0
#define DROPBEAR_3DES 0
#define DROPBEAR_ENABLE_CBC_MODE 0
#define DROPBEAR_ENABLE_CTR_MODE 1
#define DROPBEAR_ENABLE_GCM_MODE 0
#define DROPBEAR_SHA2_256_HMAC 1
#define DROPBEAR_SHA1_HMAC 0

/* Disable legacy & heavy PQ algorithms for Phase 1 footprint/speed. */
#define DROPBEAR_RSA 0
#define DROPBEAR_DSS 0
#define DROPBEAR_ECDSA 0
#define DROPBEAR_DH_GROUP14_SHA256 0
#define DROPBEAR_DH_GROUP14_SHA1 0
#define DROPBEAR_DH_GROUP16 0
#define DROPBEAR_DH_GROUP1 0
#define DROPBEAR_ECDH 0
#define DROPBEAR_MLKEM768 0
#define DROPBEAR_SNTRUP761 0

/* Paths and defaults. */
#define DROPBEAR_PATH_SSH_PROGRAM "/bin/dbclient"
#define DEFAULT_PATH "/bin:/usr/bin"
#define DEFAULT_ROOT_PATH "/bin:/usr/bin"
#define DSS_PRIV_FILENAME "/etc/dropbear/dropbear_dss_host_key"
#define RSA_PRIV_FILENAME "/etc/dropbear/dropbear_rsa_host_key"
#define ECDSA_PRIV_FILENAME "/etc/dropbear/dropbear_ecdsa_host_key"
#define ED25519_PRIV_FILENAME "/etc/dropbear/dropbear_ed25519_host_key"

/* Keep -v trace support available during bring-up. */
#define DEBUG_TRACE 2

#endif /* OS01_DROPBEAR_LOCALOPTIONS_H */
