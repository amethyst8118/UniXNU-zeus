/* dropbear for zeus (build-zeus-ssh.sh copies this into the build), after akshaynexus/iOSPlus10 userland/ssh/localoptions.h (MIT). Keys only. */
#define DROPBEAR_SVR_PUBKEY_AUTH 1
#define DROPBEAR_SVR_PASSWORD_AUTH 0
#define DROPBEAR_SVR_PAM_AUTH 0
#define DROPBEAR_ED25519 1
#define DROPBEAR_ECDSA 1
#define DROPBEAR_X11FWD 0
#define DROPBEAR_SVR_AGENTFWD 0
#define DROPBEAR_CLI_AGENTFWD 0
#define DROPBEAR_SVR_LOCALTCPFWD 0
#define DROPBEAR_SVR_REMOTETCPFWD 0
#define DROPBEAR_SVR_LOCALSTREAMFWD 0
#define DROPBEAR_SVR_REMOTESTREAMFWD 0
#define DROPBEAR_SFTPSERVER 0
#define DO_MOTD 0
/* Darwin has no setresgid(). */
#define DROPBEAR_SVR_DROP_PRIVS 0
/* Made on the phone at the first start (-R) and kept on the Data volume. */
#define DSS_PRIV_FILENAME "/private/var/db/unixnu-ssh/dss_host_key"
#define RSA_PRIV_FILENAME "/private/var/db/unixnu-ssh/rsa_host_key"
#define ECDSA_PRIV_FILENAME "/private/var/db/unixnu-ssh/ecdsa_host_key"
#define ED25519_PRIV_FILENAME "/private/var/db/unixnu-ssh/ed25519_host_key"
#define DEFAULT_PATH "/usr/bin:/bin:/usr/sbin:/sbin:/usr/libexec:/private/var/db/unixnu-ssh/bin"
#define DEFAULT_ROOT_PATH DEFAULT_PATH
