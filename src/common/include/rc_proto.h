#ifndef RC_PROTO_H
#define RC_PROTO_H

/*
 * repoctld control protocol (UNIX stream socket, one request per connection)
 *
 *   request  := VERB *( SP arg ) LF [ payload ]
 *   arg      := percent-encoded bytes (anything outside [A-Za-z0-9._~:/@+=,*-]
 *               is written as %XX), never empty ("%" alone encodes "")
 *   payload  := exactly <size> raw bytes, only for UPLOAD <repo> <file> <size>
 *
 *   response := "OK" [ SP text ] LF *body-line
 *             | "ERR" SP code SP text LF
 *   body     := lines until the server closes the connection. Tabular
 *               output starts with a header line "#col1<TAB>col2...".
 *
 * Error codes: EINVAL ENOENT EEXIST EPARSE EIO EPERM ENOTSUP ETOOBIG EBUSY
 */

#include <stddef.h>
#include <sys/types.h>

#define RC_PROTO_MAX_LINE (64u * 1024u)

int rc_write_all(int fd, const void *data, size_t size);
/* Read exactly `size` bytes; 0 on success, -1 on error/EOF. */
int rc_read_exact(int fd, void *data, size_t size);
/*
 * Read one LF-terminated line (LF stripped, CR before LF stripped) of at
 * most `max` bytes. *line is malloc()ed. Returns 1 line, 0 EOF, -1 error.
 */
int rc_read_line(int fd, char **line, size_t max);

/* Percent-encode one argument (malloc()ed). */
char *rc_arg_encode(const char *text);
/*
 * Split a request line into decoded arguments. *argv (and each element)
 * malloc()ed; free with rc_argv_free(). Returns 0 on success.
 */
int rc_split_args(const char *line, char ***argv, size_t *argc);
void rc_argv_free(char **argv, size_t argc);

/* Build "VERB a b c\n" with encoded arguments (malloc()ed). */
char *rc_request_build(size_t argc, const char *const *argv);

int rc_unix_connect(const char *path);
/* Set send/receive timeouts on a socket (seconds, 0 = none). */
void rc_socket_timeouts(int fd, unsigned seconds);

/* Copy exactly `size` bytes from `in` to `out` using a heap buffer. */
int rc_copy_fd(int in, int out, unsigned long long size);

#endif /* RC_PROTO_H */
