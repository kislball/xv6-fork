#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "kernel/fs.h"
#include "user/user.h"

#define CHUNK         (16 * BSIZE)
#define MAXFILE_BYTES ((uint64)MAXFILE * BSIZE)

#define LCG_A 6364136223846793005ULL
#define LCG_C 1442695040888963407ULL

static uchar expected[CHUNK];
static uchar actual[CHUNK];

static int
parse_uint64(const char *s, uint64 *out)
{
  uint64 value = 0;

  if (*s == '\0')
    return -1;
  for (; *s; s++) {
    if (*s < '0' || *s > '9')
      return -1;
    uint digit = *s - '0';
    if (value > (~(uint64)0 - digit) / 10)
      return -1;
    value = value * 10 + digit;
  }
  *out = value;
  return 0;
}

static void
fill_chunk(uchar *buf, int len, uint64 *state)
{
  const int word_size = sizeof(*state);
  for (int i = 0; i < len; i += word_size) {
    int n = len - i;
    if (n > word_size)
      n = word_size;
    *state = *state * LCG_A + LCG_C;
    memmove(buf + i, state, n);
  }
}

static int
stat_file(int fd, struct stat *st)
{
  if (fstat(fd, st) < 0) {
    fprintf(2, "testfs: fstat failed\n");
    return 1;
  }
  if (st->type != T_FILE) {
    fprintf(2, "testfs: expected a regular file\n");
    return 1;
  }
  return 0;
}

static int
transfer(int fd, int create, uint64 size, uint64 seed)
{
  struct stat st;
  if (stat_file(fd, &st))
    return 1;
  if (!create && st.size != size) {
    fprintf(2, "testfs: size mismatch: expected %lu, file is %lu\n", size,
            st.size);
    return 1;
  }

  for (uint64 offset = 0; offset < size;) {
    uint64 remaining = size - offset;
    int len = remaining > CHUNK ? CHUNK : (int)remaining;
    fill_chunk(expected, len, &seed);

    int n = create ? write(fd, expected, len) : read(fd, actual, len);
    if (n != len) {
      fprintf(2, "testfs: %s at offset %lu returned %d (expected %d)\n",
              create ? "write" : "read", offset, n, len);
      return 1;
    }

    if (!create) {
      for (int i = 0; i < len; i++) {
        if (actual[i] != expected[i]) {
          fprintf(2,
                  "testfs: mismatch at offset %lu: got 0x%x, expected 0x%x\n",
                  offset + i, (uint)actual[i], (uint)expected[i]);
          return 1;
        }
      }
    }
    offset += len;
  }
  return 0;
}

static int
skip_chunks(int fd, uint64 end)
{
  for (uint64 pos = 0; pos < end; pos += CHUNK) {
    if (read(fd, actual, CHUNK) != CHUNK) {
      fprintf(2, "testfs: cannot read chunk at offset %lu\n", pos);
      return 1;
    }
  }
  return 0;
}

static int
corrupt(const char *path, uint64 offset)
{
  int fd = open(path, O_RDWR);
  if (fd < 0) {
    fprintf(2, "testfs: cannot open %s for corruption\n", path);
    return 1;
  }

  struct stat st;
  int result = 1;
  if (stat_file(fd, &st))
    goto out;
  if (offset >= st.size) {
    fprintf(2, "testfs: offset %lu outside file of %lu bytes\n", offset,
            st.size);
    goto out;
  }

  int rd = open(path, O_RDONLY);
  if (rd < 0) {
    fprintf(2, "testfs: cannot open %s for reading\n", path);
    goto out;
  }
  struct stat src;
  if (stat_file(rd, &src)) {
    close(rd);
    goto out;
  }
  if (src.dev != st.dev || src.ino != st.ino || src.size != st.size) {
    fprintf(2, "testfs: file changed while opening %s\n", path);
    close(rd);
    goto out;
  }

  uint64 start = offset - offset % CHUNK;
  uint64 remaining = st.size - start;
  int len = remaining > CHUNK ? CHUNK : (int)remaining;
  if (skip_chunks(fd, start) || skip_chunks(rd, start)) {
    close(rd);
    goto out;
  }
  int n = read(rd, actual, len);
  close(rd);
  if (n != len) {
    fprintf(2, "testfs: cannot read chunk at offset %lu\n", start);
    goto out;
  }

  actual[offset - start] ^= 1;
  if (write(fd, actual, len) != len) {
    fprintf(2, "testfs: cannot rewrite chunk at offset %lu\n", start);
    goto out;
  }
  result = 0;

out:
  if (close(fd) < 0) {
    fprintf(2, "testfs: close failed\n");
    return 1;
  }
  if (!result)
    printf("testfs: flipped one bit in %s at byte offset %lu\n", path, offset);
  return result;
}

int
main(int argc, char *argv[])
{
  if (argc == 4 && strcmp(argv[1], "corrupt") == 0) {
    uint64 offset;
    if (parse_uint64(argv[3], &offset) < 0) {
      fprintf(2, "testfs: offset must be an unsigned 64-bit decimal integer\n");
      exit(1);
    }
    exit(corrupt(argv[2], offset));
  }
  if (argc != 5 || (strcmp(argv[1], "create") && strcmp(argv[1], "check"))) {
    fprintf(2, "usage: testfs create|check <file> <size in bytes> <seed>\n");
    fprintf(2, "       testfs corrupt <file> <byte offset>\n");
    exit(1);
  }

  uint64 size, seed;
  if (parse_uint64(argv[3], &size) < 0 || size > MAXFILE_BYTES) {
    fprintf(2, "testfs: size must be a decimal integer from 0 to %lu\n",
            MAXFILE_BYTES);
    exit(1);
  }
  if (parse_uint64(argv[4], &seed) < 0) {
    fprintf(2, "testfs: seed must be an unsigned 64-bit decimal integer\n");
    exit(1);
  }

  int create = strcmp(argv[1], "create") == 0;
  int fd = open(argv[2], create ? O_CREATE | O_WRONLY | O_TRUNC : O_RDONLY);
  if (fd < 0) {
    fprintf(2, "testfs: cannot %s %s\n", create ? "create" : "open", argv[2]);
    exit(1);
  }

  int result = transfer(fd, create, size, seed);
  if (close(fd) < 0) {
    fprintf(2, "testfs: close failed\n");
    result = 1;
  }
  if (!result)
    printf("testfs: %s %s (%lu bytes)\n", create ? "created" : "verified",
           argv[2], size);
  exit(result);
}
