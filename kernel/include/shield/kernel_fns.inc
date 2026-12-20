/* What the kernel offers to the app (kernel_abi.h). Only add at the end. */
/* starts the system: rootfs and data folders; 0 when it is up */
SHIELD_KFN(int, boot, (const char *rootfs, const char *data))
/* blocks until the system stops; the mode it stopped with */
SHIELD_KFN(int, wait, (void))
SHIELD_KFN(void, input, (int tty, const char *data, size_t n))
SHIELD_KFN(void, resize, (int tty, int cols, int rows))
SHIELD_KFN(void, shutdown, (int mode))
/* a request of the interface (userland/session.h); *out is freed with release */
SHIELD_KFN(int, session, (int argc, const char *const *argv, const size_t *lens, char **out, size_t *out_len))
/* windows of programs (userland/appwin.h): 1 with a frame in *out (release it), 0 when the program ended */
SHIELD_KFN(int, window_frame, (int64_t id, int seen, int timeout_ms, char **out, size_t *out_len))
SHIELD_KFN(void, window_event, (int64_t id, const char *event, size_t n))
/* the package being installed now: percentage | seconds left << 8, or -1 */
SHIELD_KFN(int, install_progress, (void))
SHIELD_KFN(void, release, (void *p))
/* the build of the kernel, for Configurações */
SHIELD_KFN(const char *, version, (void))
