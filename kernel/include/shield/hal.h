/*
 * Shield OS - hardware abstraction layer (HAL).
 * On Android it is implemented in jni/shield_jni.cpp (bridges to Java);
 * in the host version, in hal/hal_host.c.
 */
#ifndef SHIELD_HAL_H
#define SHIELD_HAL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HAL_SENSOR_ACCEL 0
#define HAL_SENSOR_GYRO  1
#define HAL_SENSOR_LIGHT 2
#define HAL_SENSOR_MAGNETIC 3

void hal_console_output(int tty, const char *data, size_t n);
int hal_battery(int *level, int *charging, float *temp_c);
int hal_sensor(int type, float v[3]);
int hal_location(double *lat, double *lon, double *acc);
int hal_vibrate(int ms);
int hal_device_info(char *buf, size_t n);
int hal_usb_devices(char *buf, size_t n); /* one line per device: vid:pid TAB kind TAB maker TAB name */
int hal_random(uint8_t *buf, size_t n);
int hal_net_fetch(const char *url, char **out, size_t *len);
int hal_pkg_fetch(const char *name, int build, void (*progress)(long done, long total), char **out, size_t *len);
int hal_tor_start(const char *lib, size_t n, int (*step)(long done, long total));
void hal_tor_stop(void);
int hal_tor_config(const char *text); /* writes the torrc Tor reads when it starts; the kernel checked every line */
int hal_download(const char *url, int fd, int tor, int (*step)(long done, long total), char *reply, size_t n); /* closes fd */
/* browser connections: host:port, through Tor's SOCKS5 when socks > 0, with the system's TLS when tls (the
 * certificate must belong to host). isolation separates Tor circuits and TLS sessions. *fd: a local socket */
int hal_conn_open(const char *host, int port, int tls, int socks, const char *isolation, int *fd);
int hal_tool_run(const char *dex, size_t n, const char *req, size_t rn, char **out, size_t *len);
int hal_java_start(const char *code, size_t n, int *sock);
void hal_java_stop(int id);
int hal_app_key(char hex[65]);
/* a program library of a package, already checked by the kernel: loads it and answers the address of
 * its symbol in *sym. name: the library; sha: hex SHA-256 of data, a name for the file it may need */
int hal_native_load(const char *name, const char *sha, const void *data, size_t n, void **sym);
int hal_open_window(const char *path);
int hal_device_secret(uint8_t out[32]);
void hal_power_event(int state);
/* real drives (USB pen drives and HDs) through the USB driver of the system itself, not the Android storage.
 * list: one line per drive: name TAB vid:pid TAB model TAB sectors TAB sector size TAB open (1/0); sizes are 0
 * until the drive is opened. open asks Android for the USB permission the first time and takes the drive. */
int hal_raw_list(char *buf, size_t n);
int hal_raw_open(const char *name, uint64_t *sectors, uint32_t *ssize);
int hal_raw_io(const char *name, int write, uint64_t lba, uint32_t count, void *buf);
int hal_raw_close(const char *name);

#ifdef __cplusplus
}
#endif
#endif
