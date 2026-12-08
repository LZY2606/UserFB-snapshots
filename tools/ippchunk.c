//
// Read an IPP message the way a non-blocking server or proxy does and compare
// the result with a single blocking read of the same bytes.
//
// Usage:
//
//   ippchunk [--chunk N | --random MIN-MAX] [--seed N] [--repeat N] [--dump] FILE ...
//
// The file is first read with a blocking ippReadIO call.  It is then read
// again with non-blocking ippReadIO calls while the bytes "arrive" in chunks
// of N bytes (or a random size between MIN and MAX bytes).  Any difference in
// the decoded message, or in the document data left after the message, is
// reported.  The CPU time used by both reads is printed as well.
//
// Copyright © 2021-2026 by OpenPrinting.
//
// Licensed under Apache License v2.0.  See the file "LICENSE" for more
// information.
//

#include <cups/cups.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>


typedef struct src_s			// Byte source
{
  const unsigned char	*data;		// Message bytes
  size_t		length,		// Total length
			avail,		// Bytes that have "arrived"
			pos;		// Bytes consumed by the reader
} src_t;

typedef struct text_s			// Growing text buffer
{
  char		*data;			// Text
  size_t	used, size;		// Used/allocated bytes
} text_t;

static unsigned	rng_state = 1;		// Pseudo-random state


static unsigned
rng(void)
{
  rng_state = rng_state * 1103515245u + 12345u;
  return ((rng_state >> 8) & 0xffffff);
}


static double
cpu_time(void)
{
  struct rusage	ru;			// Resource usage

  getrusage(RUSAGE_SELF, &ru);

  return (ru.ru_utime.tv_sec + ru.ru_stime.tv_sec + 0.000001 * (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec));
}


static ssize_t
src_read(src_t *src, ipp_uchar_t *buffer, size_t bytes)
{
  size_t	n = src->avail - src->pos;

  if (n > bytes)
    n = bytes;

  memcpy(buffer, src->data + src->pos, n);
  src->pos += n;

  return ((ssize_t)n);
}


static void
text_add(text_t *t, const char *format, ...)
{
  va_list	ap;			// Arguments
  char		buffer[65536];		// Line buffer
  int		n;			// Length


  va_start(ap, format);
  n = vsnprintf(buffer, sizeof(buffer), format, ap);
  va_end(ap);

  if (n < 0)
    return;
  if ((size_t)n >= sizeof(buffer))
    n = sizeof(buffer) - 1;

  if (t->used + (size_t)n + 1 > t->size)
  {
    t->size = (t->size + (size_t)n + 1) * 2;
    t->data = realloc(t->data, t->size);
  }

  memcpy(t->data + t->used, buffer, (size_t)n + 1);
  t->used += (size_t)n;
}


static void
dump_ipp(text_t *t, ipp_t *ipp, int indent)
{
  ipp_attribute_t	*attr;		// Current attribute
  size_t		i, j, count;	// Looping vars


  for (attr = ippGetFirstAttribute(ipp); attr; attr = ippGetNextAttribute(ipp))
  {
    const char	*name = ippGetName(attr);
    ipp_tag_t	vtag = ippGetValueTag(attr);

    if (!name)
    {
      text_add(t, "%*s----\n", indent, "");
      continue;
    }

    count = ippGetCount(attr);
    text_add(t, "%*s%s %s %s[%u]", indent, "", ippTagString(ippGetGroupTag(attr)), name, ippTagString(vtag), (unsigned)count);

    for (i = 0; i < count; i ++)
    {
      switch (vtag)
      {
        case IPP_TAG_INTEGER :
        case IPP_TAG_ENUM :
            text_add(t, " %d", ippGetInteger(attr, i));
            break;
        case IPP_TAG_BOOLEAN :
            text_add(t, " %s", ippGetBoolean(attr, i) ? "true" : "false");
            break;
        case IPP_TAG_RANGE :
            {
              int upper, lower = ippGetRange(attr, i, &upper);
              text_add(t, " %d-%d", lower, upper);
            }
            break;
        case IPP_TAG_RESOLUTION :
            {
              int yres; ipp_res_t units; int xres = ippGetResolution(attr, i, &yres, &units);
              text_add(t, " %dx%d/%d", xres, yres, (int)units);
            }
            break;
        case IPP_TAG_DATE :
            {
              const ipp_uchar_t *d = ippGetDate(attr, i);
              text_add(t, " date:");
              for (j = 0; j < 11; j ++)
                text_add(t, "%02x", d[j]);
            }
            break;
        case IPP_TAG_BEGIN_COLLECTION :
            text_add(t, " {\n");
            dump_ipp(t, ippGetCollection(attr, i), indent + 2);
            text_add(t, "%*s}", indent, "");
            break;
        case IPP_TAG_TEXTLANG :
        case IPP_TAG_NAMELANG :
        case IPP_TAG_TEXT :
        case IPP_TAG_NAME :
        case IPP_TAG_KEYWORD :
        case IPP_TAG_URI :
        case IPP_TAG_URISCHEME :
        case IPP_TAG_CHARSET :
        case IPP_TAG_LANGUAGE :
        case IPP_TAG_MIMETYPE :
        case IPP_TAG_RESERVED_STRING :
            {
              const char *lang = NULL, *s = ippGetString(attr, i, &lang);
              text_add(t, " \"%s\"", s ? s : "(null)");
              if (lang)
                text_add(t, "@%s", lang);
            }
            break;
        default :
            {
              size_t len = 0;
              unsigned char *d = ippGetOctetString(attr, i, &len);
              unsigned sum = 0;
              for (j = 0; d && j < len; j ++)
                sum = sum * 31 + d[j];
              text_add(t, " <%u bytes %08x>", (unsigned)len, sum);
            }
            break;
      }
    }

    text_add(t, "\n");
  }
}


static void
dump_message(text_t *t, ipp_t *ipp, ipp_state_t state)
{
  int	major, minor;

  major = ippGetVersion(ipp, &minor);
  text_add(t, "state %d\nversion %d.%d op-status 0x%04x request-id %d\n", (int)state, major, minor, (int)ippGetStatusCode(ipp), ippGetRequestId(ipp));
  dump_ipp(t, ipp, 0);
}


static ipp_state_t
read_chunked(src_t *src, ipp_t *ipp, size_t minchunk, size_t maxchunk)
{
  ipp_state_t	state = ippGetState(ipp);
  int		idle = 0;		// Calls without new data consumed


  src->avail = src->pos = 0;

  for (;;)
  {
    size_t	oldpos = src->pos;

    if (src->pos == src->avail && src->avail < src->length)
    {
      // Deliver the next chunk...
      size_t n = minchunk + (maxchunk > minchunk ? rng() % (maxchunk - minchunk + 1) : 0);

      src->avail += n;
      if (src->avail > src->length)
        src->avail = src->length;
    }

    state = ippReadIO(src, (ipp_io_cb_t)src_read, false, NULL, ipp);

    if (state == IPP_STATE_DATA || state == IPP_STATE_ERROR)
      break;

    if (src->avail == src->length && src->pos == oldpos)
    {
      if (++ idle > 10000)
        break;				// Incomplete message
    }
    else
      idle = 0;
  }

  return (state);
}


int
main(int  argc,
     char *argv[])
{
  int		i;			// Looping var
  size_t	minchunk = 1, maxchunk = 64;
					// Chunk sizes
  int		repeat = 1, dump = 0, status = 0;
  unsigned	seed = 1;


  for (i = 1; i < argc; i ++)
  {
    if (!strcmp(argv[i], "--chunk") && i + 1 < argc)
    {
      minchunk = maxchunk = (size_t)strtoul(argv[++ i], NULL, 10);
    }
    else if (!strcmp(argv[i], "--random") && i + 1 < argc)
    {
      char *ptr;
      minchunk = (size_t)strtoul(argv[++ i], &ptr, 10);
      maxchunk = (*ptr == '-') ? (size_t)strtoul(ptr + 1, NULL, 10) : minchunk;
    }
    else if (!strcmp(argv[i], "--seed") && i + 1 < argc)
    {
      seed = (unsigned)strtoul(argv[++ i], NULL, 10);
    }
    else if (!strcmp(argv[i], "--repeat") && i + 1 < argc)
    {
      repeat = atoi(argv[++ i]);
    }
    else if (!strcmp(argv[i], "--dump"))
    {
      dump = 1;
    }
    else if (argv[i][0] == '-')
    {
      fputs("Usage: ippchunk [--chunk N | --random MIN-MAX] [--seed N] [--repeat N] [--dump] FILE ...\n", stderr);
      return (1);
    }
    else
    {
      FILE		*fp;		// File
      unsigned char	*data;		// File data
      long		length;		// File length
      src_t		src;		// Source
      text_t		one = { NULL, 0, 0 }, chunked = { NULL, 0, 0 };
      ipp_t		*ipp;		// Message
      ipp_state_t	state;		// Read state
      size_t		onepos = 0, chunkpos = 0;
      double		start, onetime = 0.0, chunktime = 0.0;
      int		r;		// Repeat count

      if (minchunk < 1)
        minchunk = 1;
      if (maxchunk < minchunk)
        maxchunk = minchunk;

      if ((fp = fopen(argv[i], "rb")) == NULL)
      {
        perror(argv[i]);
        return (1);
      }

      fseek(fp, 0, SEEK_END);
      length = ftell(fp);
      rewind(fp);
      data = malloc((size_t)length + 1);
      if (fread(data, 1, (size_t)length, fp) != (size_t)length)
      {
        perror(argv[i]);
        return (1);
      }
      fclose(fp);

      src.data   = data;
      src.length = (size_t)length;

      for (r = 0; r < repeat; r ++)
      {
        // One blocking read of the whole message...
        src.avail = src.length;
        src.pos   = 0;
        ipp       = ippNew();
        start     = cpu_time();
        state     = ippReadIO(&src, (ipp_io_cb_t)src_read, true, NULL, ipp);
        onetime   += cpu_time() - start;
        onepos    = src.pos;

        if (r == 0)
          dump_message(&one, ipp, state);
        ippDelete(ipp);

        // Non-blocking reads as the data arrives...
        rng_state = seed + (unsigned)r;
        ipp       = ippNew();
        start     = cpu_time();
        state     = read_chunked(&src, ipp, minchunk, maxchunk);
        chunktime += cpu_time() - start;
        chunkpos  = src.pos;

        if (r == 0)
          dump_message(&chunked, ipp, state);
        ippDelete(ipp);
      }

      if (dump)
        fputs(chunked.data, stdout);

      printf("%s: %ld bytes, IPP message %u bytes, chunks %u-%u\n", argv[i], length, (unsigned)onepos, (unsigned)minchunk, (unsigned)maxchunk);

      if (strcmp(one.data, chunked.data))
      {
        // Show the first line that differs...
        const char	*a = one.data, *b = chunked.data;
        int		line = 1;

        while (*a && *a == *b)
        {
          if (*a == '\n')
            line ++;
          a ++;
          b ++;
        }

        while (a > one.data && a[-1] != '\n')
          a --;
        while (b > chunked.data && b[-1] != '\n')
          b --;

        printf("  MISMATCH: decoded message differs from the one-shot read at dump line %d\n", line);
        printf("    one-shot: %.*s\n", (int)strcspn(a, "\n"), a);
        printf("    chunked : %.*s\n", (int)strcspn(b, "\n"), b);
        status = 1;
      }
      else if (onepos != chunkpos)
      {
        printf("  MISMATCH: %u bytes of document data left after the message, expected %u\n", (unsigned)(src.length - chunkpos), (unsigned)(src.length - onepos));
        status = 1;
      }
      else
        puts("  OK: same message and document data as the one-shot read");

      printf("  CPU: one-shot %.3f ms, chunked %.3f ms (x%.1f)\n", 1000.0 * onetime / repeat, 1000.0 * chunktime / repeat, onetime > 0.0 ? chunktime / onetime : 0.0);

      free(one.data);
      free(chunked.data);
      free(data);
    }
  }

  return (status);
}
