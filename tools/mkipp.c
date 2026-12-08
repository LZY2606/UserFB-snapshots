//
// Generate sample IPP messages for exercising ippReadIO.
//
// Usage:
//
//   mkipp printer-attrs FILENAME [SCALE [SEED]]
//   mkipp get-jobs FILENAME [SCALE [SEED]]
//   mkipp print-job FILENAME [SCALE [SEED]]
//
// "printer-attrs" writes a Get-Printer-Attributes response shaped like the
// ones sent by current IPP Everywhere printers (media-col-database,
// job-presets-supported, printer-icc-profiles, ...).  "get-jobs" writes a
// Get-Jobs response with one job group per job.  "print-job" writes a
// Print-Job request followed by document data.  SCALE multiplies the size of
// the larger 1setOf attributes.
//
// Copyright © 2021-2026 by OpenPrinting.
//
// Licensed under Apache License v2.0.  See the file "LICENSE" for more
// information.
//

#include <cups/cups.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


typedef struct mem_s			// Memory buffer
{
  unsigned char	*data;			// Data
  size_t	used, size;		// Used/allocated bytes
} mem_t;

static unsigned	rng_state = 1;		// Pseudo-random state


static unsigned
rng(void)
{
  rng_state = rng_state * 1103515245u + 12345u;
  return ((rng_state >> 8) & 0xffffff);
}


static ssize_t
mem_write(mem_t *mem, ipp_uchar_t *buffer, size_t bytes)
{
  if (mem->used + bytes > mem->size)
  {
    size_t newsize = (mem->size + bytes) * 2;
    unsigned char *temp = realloc(mem->data, newsize);

    if (!temp)
      return (-1);

    mem->data = temp;
    mem->size = newsize;
  }

  memcpy(mem->data + mem->used, buffer, bytes);
  mem->used += bytes;

  return ((ssize_t)bytes);
}


static const char * const media_names[] =
{
  "na_letter_8.5x11in", "na_legal_8.5x14in", "iso_a4_210x297mm", "iso_a5_148x210mm",
  "iso_a3_297x420mm", "na_executive_7.25x10.5in", "na_number-10_4.125x9.5in",
  "iso_dl_110x220mm", "iso_c5_162x229mm", "jpn_hagaki_100x148mm", "na_index-4x6_4x6in",
  "na_5x7_5x7in", "om_small-photo_100x150mm", "roc_16k_7.75x10.75in", "na_ledger_11x17in"
};

static const int media_dims[][2] =
{
  { 21590, 27940 }, { 21590, 35560 }, { 21000, 29700 }, { 14800, 21000 },
  { 29700, 42000 }, { 18415, 26670 }, { 10477, 24130 }, { 11000, 22000 },
  { 16200, 22900 }, { 10000, 14800 }, { 10160, 15240 }, { 12700, 17780 },
  { 10000, 15000 }, { 19685, 27305 }, { 27940, 43180 }
};

static const char * const sources[] = { "auto", "main", "manual", "tray-1", "tray-2", "by-pass-tray", "photo" };
static const char * const types[] = { "stationery", "stationery-letterhead", "photographic-glossy", "photographic-matte", "envelope", "labels", "cardstock", "transparency" };
static const char * const finishings_kw[] = { "staple-top-left", "punch-dual-left", "fold-half", "trim-after-pages", "bind-left", "none" };


static ipp_t *
make_media_col(int idx, bool with_extras)
{
  ipp_t	*col = ippNew(),		// media-col value
	*size = ippNew();		// media-size value
  int	m = idx % (int)(sizeof(media_names) / sizeof(media_names[0]));
  int	margin = (idx & 1) ? 0 : 423;


  ippAddInteger(size, IPP_TAG_ZERO, IPP_TAG_INTEGER, "x-dimension", media_dims[m][0]);
  ippAddInteger(size, IPP_TAG_ZERO, IPP_TAG_INTEGER, "y-dimension", media_dims[m][1]);

  ippAddString(col, IPP_TAG_ZERO, IPP_TAG_KEYWORD, "media-key", NULL, media_names[m]);
  ippAddCollection(col, IPP_TAG_ZERO, "media-size", size);
  ippDelete(size);
  ippAddInteger(col, IPP_TAG_ZERO, IPP_TAG_INTEGER, "media-bottom-margin", margin);
  ippAddInteger(col, IPP_TAG_ZERO, IPP_TAG_INTEGER, "media-left-margin", margin);
  ippAddInteger(col, IPP_TAG_ZERO, IPP_TAG_INTEGER, "media-right-margin", margin);
  ippAddInteger(col, IPP_TAG_ZERO, IPP_TAG_INTEGER, "media-top-margin", margin);
  ippAddString(col, IPP_TAG_ZERO, IPP_TAG_KEYWORD, "media-source", NULL, sources[(idx / 3) % 7]);
  ippAddString(col, IPP_TAG_ZERO, IPP_TAG_KEYWORD, "media-type", NULL, types[(idx / 5) % 8]);

  if (with_extras)
  {
    ipp_t *props = ippNew();		// media-source-properties value

    ippAddInteger(props, IPP_TAG_ZERO, IPP_TAG_ENUM, "media-source-feed-direction", 3 + (idx & 1));
    ippAddInteger(props, IPP_TAG_ZERO, IPP_TAG_ENUM, "media-source-feed-orientation", 3);
    ippAddCollection(col, IPP_TAG_ZERO, "media-source-properties", props);
    ippDelete(props);
    ippAddStringf(col, IPP_TAG_ZERO, IPP_TAG_NAME, "media-info", NULL, "Bandeja %d - papel %s", idx % 4 + 1, media_names[m]);
    ippAddInteger(col, IPP_TAG_ZERO, IPP_TAG_INTEGER, "media-weight-metric", 75 + (idx % 9) * 10);
  }

  return (col);
}


static void
add_printer_group(ipp_t *ipp, int scale, int which)
{
  ipp_attribute_t *attr;		// Current attribute
  int		i, j, count;		// Looping vars
  char		buffer[1024];		// String buffer


  ippAddStringf(ipp, IPP_TAG_PRINTER, IPP_TAG_NAME, "printer-name", NULL, "Office_%d", which);
  ippAddString(ipp, IPP_TAG_PRINTER, IPP_TAG_TEXTLANG, "printer-info", "fr-ca", "Imprimante du 3e étage – salle 312");
  ippAddString(ipp, IPP_TAG_PRINTER, IPP_TAG_TEXT, "printer-location", NULL, "3F / 312 号会议室旁");
  ippAddString(ipp, IPP_TAG_PRINTER, IPP_TAG_NAMELANG, "printer-organization", "de", "Büro Nord");
  ippAddStringf(ipp, IPP_TAG_PRINTER, IPP_TAG_URI, "printer-uri-supported", NULL, "ipps://printer%d.local:631/ipp/print", which);
  ippAddInteger(ipp, IPP_TAG_PRINTER, IPP_TAG_ENUM, "printer-state", 3 + which % 3);
  ippAddBoolean(ipp, IPP_TAG_PRINTER, "printer-is-accepting-jobs", which % 2 == 0);
  ippAddDate(ipp, IPP_TAG_PRINTER, "printer-current-time", ippTimeToDate(1765000000 + which));
  ippAddRange(ipp, IPP_TAG_PRINTER, "copies-supported", 1, 999);
  ippAddOutOfBand(ipp, IPP_TAG_PRINTER, IPP_TAG_UNKNOWN, "printer-geo-location");
  ippAddOutOfBand(ipp, IPP_TAG_PRINTER, IPP_TAG_NOVALUE, "printer-dns-sd-name");

  {
    static const char * const formats[] = { "application/pdf", "application/octet-stream", "image/jpeg", "image/png", "image/pwg-raster", "image/urf", "application/vnd.hp-PCL", "application/postscript", "text/plain" };
    ippAddStrings(ipp, IPP_TAG_PRINTER, IPP_TAG_MIMETYPE, "document-format-supported", sizeof(formats) / sizeof(formats[0]), NULL, formats);
  }

  {
    int xres[] = { 300, 600, 1200, 600 }, yres[] = { 300, 600, 1200, 1200 };
    ippAddResolutions(ipp, IPP_TAG_PRINTER, "printer-resolution-supported", 4, IPP_RES_PER_INCH, xres, yres);
  }

  // integer + rangeOfInteger mix, which ippReadIO converts to rangeOfInteger
  attr = ippAddIntegers(ipp, IPP_TAG_PRINTER, IPP_TAG_INTEGER, "number-up-supported", 3, (int[]){ 1, 2, 4 });
  ippSetRange(ipp, &attr, 3, 6, 16);

  count = 12 * scale;
  attr  = ippAddStrings(ipp, IPP_TAG_PRINTER, IPP_TAG_KEYWORD, "media-supported", (size_t)count, NULL, NULL);
  for (i = 0; i < count; i ++)
  {
    snprintf(buffer, sizeof(buffer), "custom_w%d_%dx%dmm", i, 50 + i % 250, 80 + (i * 7) % 300);
    ippSetString(ipp, &attr, (size_t)i, i < 15 ? media_names[i] : buffer);
  }

  count = 10 * scale;
  for (i = 0, attr = NULL; i < count; i ++)
  {
    ipp_t *col = make_media_col(i + which, (rng() % 3) == 0);

    if (!attr)
      attr = ippAddCollection(ipp, IPP_TAG_PRINTER, "media-col-database", col);
    else
      ippSetCollection(ipp, &attr, ippGetCount(attr), col);

    ippDelete(col);
  }

  {
    ipp_t *col = make_media_col(2, true);
    ippAddCollection(ipp, IPP_TAG_PRINTER, "media-col-default", col);
    ippDelete(col);
  }

  // job-presets-supported: collections nested three deep
  count = 2 + scale / 2;
  for (i = 0, attr = NULL; i < count; i ++)
  {
    ipp_t *preset = ippNew(), *mcol = make_media_col(i * 3, true);
    ipp_attribute_t *fattr = NULL;

    ippAddStringf(preset, IPP_TAG_ZERO, IPP_TAG_NAME, "preset-name", NULL, "preset-%d", i);
    ippAddCollection(preset, IPP_TAG_ZERO, "media-col", mcol);
    ippDelete(mcol);

    for (j = 0; j < 1 + (i % 3); j ++)
    {
      ipp_t *fcol = ippNew();

      ippAddString(fcol, IPP_TAG_ZERO, IPP_TAG_KEYWORD, "finishing-template", NULL, finishings_kw[(i + j) % 6]);
      ippAddRanges(fcol, IPP_TAG_ZERO, "job-pages-per-set", 1, (int[]){ 1 }, (int[]){ 2 + j });

      if (!fattr)
        fattr = ippAddCollection(preset, IPP_TAG_ZERO, "finishings-col", fcol);
      else
        ippSetCollection(preset, &fattr, ippGetCount(fattr), fcol);

      ippDelete(fcol);
    }

    ippAddInteger(preset, IPP_TAG_ZERO, IPP_TAG_INTEGER, "copies", 1 + i % 5);

    // Per-page overrides (cover, inserts, chapter starts) for the larger presets...
    if (i % 2 == 0)
    {
      ipp_attribute_t *oattr = NULL;
      int noverrides = 3 * scale;

      for (j = 0; j < noverrides; j ++)
      {
        ipp_t *ocol = ippNew(), *omcol = make_media_col(i + j, j % 4 == 0);

        ippAddRanges(ocol, IPP_TAG_ZERO, "pages", 1, (int[]){ 1 + j * 8 }, (int[]){ 4 + j * 8 });
        ippAddRanges(ocol, IPP_TAG_ZERO, "document-numbers", 1, (int[]){ 1 }, (int[]){ 1 + j % 3 });
        ippAddCollection(ocol, IPP_TAG_ZERO, "media-col", omcol);
        ippDelete(omcol);
        ippAddString(ocol, IPP_TAG_ZERO, IPP_TAG_KEYWORD, "sides", NULL, (j & 1) ? "one-sided" : "two-sided-long-edge");
        ippAddInteger(ocol, IPP_TAG_ZERO, IPP_TAG_ENUM, "print-quality", 3 + j % 3);

        if (!oattr)
          oattr = ippAddCollection(preset, IPP_TAG_ZERO, "overrides", ocol);
        else
          ippSetCollection(preset, &oattr, ippGetCount(oattr), ocol);

        ippDelete(ocol);
      }
    }

    if (!attr)
      attr = ippAddCollection(ipp, IPP_TAG_PRINTER, "job-presets-supported", preset);
    else
      ippSetCollection(ipp, &attr, ippGetCount(attr), preset);

    ippDelete(preset);
  }

  // printer-supply / printer-input-tray octetStrings
  count = 4 + scale;
  attr  = NULL;
  for (i = 0; i < count; i ++)
  {
    snprintf(buffer, sizeof(buffer), "index=%d;class=supplyThatIsConsumed;type=toner;unit=percent;maxcapacity=100;level=%d;colorantname=%s;", i + 1, (int)(rng() % 100), (i & 1) ? "cyan" : "black");

    if (!attr)
      attr = ippAddOctetString(ipp, IPP_TAG_PRINTER, "printer-supply", buffer, strlen(buffer));
    else
      ippSetOctetString(ipp, &attr, ippGetCount(attr), buffer, strlen(buffer));
  }

  // A large octetString value (printer-icc-profiles data is often 4-30KB)
  {
    size_t	len = 2000 + (size_t)scale * 1500;
    unsigned char *blob;

    if (len > 32000)
      len = 32000;

    blob = malloc(len);
    for (i = 0; i < (int)len; i ++)
      blob[i] = (unsigned char)(rng() & 255);

    ippAddOctetString(ipp, IPP_TAG_PRINTER, "printer-firmware-patches", blob, len);
    free(blob);
  }

  // printer-icc-profiles 1setOf collection
  count = 1 + scale / 3;
  for (i = 0, attr = NULL; i < count; i ++)
  {
    ipp_t *prof = ippNew();

    ippAddStringf(prof, IPP_TAG_ZERO, IPP_TAG_NAME, "profile-name", NULL, "profile %d", i);
    ippAddStringf(prof, IPP_TAG_ZERO, IPP_TAG_URI, "profile-url", NULL, "https://printer%d.local/icc/%d.icc", which, i);

    if (!attr)
      attr = ippAddCollection(ipp, IPP_TAG_PRINTER, "printer-icc-profiles", prof);
    else
      ippSetCollection(ipp, &attr, ippGetCount(attr), prof);

    ippDelete(prof);
  }

  ippAddStrings(ipp, IPP_TAG_PRINTER, IPP_TAG_KEYWORD, "printer-state-reasons", 2, NULL, (const char *[]){ "media-low-warning", "toner-low-report" });
}


static ipp_t *
make_printer_attrs(int scale)
{
  ipp_t	*ipp = ippNew();		// Response


  ippSetVersion(ipp, 2, 0);
  ippSetStatusCode(ipp, IPP_STATUS_OK);
  ippSetRequestId(ipp, 42);
  ippAddString(ipp, IPP_TAG_OPERATION, IPP_CONST_TAG(IPP_TAG_CHARSET), "attributes-charset", NULL, "utf-8");
  ippAddString(ipp, IPP_TAG_OPERATION, IPP_CONST_TAG(IPP_TAG_LANGUAGE), "attributes-natural-language", NULL, "en-us");
  ippAddString(ipp, IPP_TAG_OPERATION, IPP_TAG_TEXT, "status-message", NULL, "successful-ok");
  add_printer_group(ipp, scale, 1);

  return (ipp);
}


static ipp_t *
make_get_jobs(int scale)
{
  ipp_t	*ipp = ippNew();		// Response
  int	i, count = 6 * scale;		// Looping vars


  ippSetVersion(ipp, 1, 1);
  ippSetStatusCode(ipp, IPP_STATUS_OK);
  ippSetRequestId(ipp, 7);
  ippAddString(ipp, IPP_TAG_OPERATION, IPP_CONST_TAG(IPP_TAG_CHARSET), "attributes-charset", NULL, "utf-8");
  ippAddString(ipp, IPP_TAG_OPERATION, IPP_CONST_TAG(IPP_TAG_LANGUAGE), "attributes-natural-language", NULL, "zh-cn");

  for (i = 0; i < count; i ++)
  {
    ipp_t *col;

    if (i > 0)
      ippAddSeparator(ipp);

    ippAddInteger(ipp, IPP_TAG_JOB, IPP_TAG_INTEGER, "job-id", 100 + i);
    ippAddStringf(ipp, IPP_TAG_JOB, IPP_TAG_URI, "job-uri", NULL, "ipp://localhost/jobs/%d", 100 + i);
    ippAddStringf(ipp, IPP_TAG_JOB, IPP_TAG_NAME, "job-name", NULL, "季度报表-%d.pdf", i);
    ippAddString(ipp, IPP_TAG_JOB, IPP_TAG_NAMELANG, "job-originating-user-name", (i & 1) ? "ja" : "en", (i & 1) ? "山田" : "mike");
    ippAddInteger(ipp, IPP_TAG_JOB, IPP_TAG_ENUM, "job-state", 3 + i % 6);
    ippAddStrings(ipp, IPP_TAG_JOB, IPP_TAG_KEYWORD, "job-state-reasons", 1 + (size_t)(i % 2), NULL, (const char *[]){ "job-printing", "media-needed" });
    ippAddDate(ipp, IPP_TAG_JOB, "time-at-creation", ippTimeToDate(1765000000 + i * 60));

    if (i % 3 == 0)
    {
      col = make_media_col(i, i % 2 == 0);
      ippAddCollection(ipp, IPP_TAG_JOB, "media-col", col);
      ippDelete(col);
    }

    if (i % 4 == 1)
      ippAddOutOfBand(ipp, IPP_TAG_JOB, IPP_TAG_NOVALUE, "job-printer-up-time");
  }

  return (ipp);
}


static ipp_t *
make_print_job(int scale)
{
  ipp_t	*ipp = ippNewRequest(IPP_OP_PRINT_JOB);
					// Request
  ipp_t	*col;				// media-col
  int	i;				// Looping var


  ippSetRequestId(ipp, 1001);
  ippAddString(ipp, IPP_TAG_OPERATION, IPP_TAG_URI, "printer-uri", NULL, "ipp://localhost/ipp/print");
  ippAddString(ipp, IPP_TAG_OPERATION, IPP_TAG_NAME, "requesting-user-name", NULL, "王小明");
  ippAddString(ipp, IPP_TAG_OPERATION, IPP_TAG_NAME, "job-name", NULL, "合同-v3.pdf");
  ippAddString(ipp, IPP_TAG_OPERATION, IPP_TAG_MIMETYPE, "document-format", NULL, "application/pdf");

  ippAddInteger(ipp, IPP_TAG_JOB, IPP_TAG_INTEGER, "copies", 2);
  ippAddString(ipp, IPP_TAG_JOB, IPP_TAG_KEYWORD, "sides", NULL, "two-sided-long-edge");
  col = make_media_col(3, true);
  ippAddCollection(ipp, IPP_TAG_JOB, "media-col", col);
  ippDelete(col);

  for (i = 0; i < scale; i ++)
  {
    ipp_t *fcol = ippNew();

    ippAddString(fcol, IPP_TAG_ZERO, IPP_TAG_KEYWORD, "finishing-template", NULL, finishings_kw[i % 6]);
    ippAddString(fcol, IPP_TAG_ZERO, IPP_TAG_TEXTLANG, "finishing-note", "zh-cn", "左上角装订");
    ippAddCollection(ipp, IPP_TAG_JOB, "finishings-col", fcol);
    ippDelete(fcol);
  }

  return (ipp);
}


int
main(int  argc,
     char *argv[])
{
  ipp_t	*ipp;				// Message
  mem_t	mem = { NULL, 0, 0 };		// Output buffer
  int	scale = 4;			// Scale
  FILE	*fp;				// Output file


  if (argc < 3)
  {
    fputs("Usage: mkipp {printer-attrs|get-jobs|print-job} FILENAME [SCALE [SEED]]\n", stderr);
    return (1);
  }

  if (argc > 3)
    scale = atoi(argv[3]);
  if (argc > 4)
    rng_state = (unsigned)strtoul(argv[4], NULL, 10);
  if (scale < 1)
    scale = 1;

  if (!strcmp(argv[1], "printer-attrs"))
    ipp = make_printer_attrs(scale);
  else if (!strcmp(argv[1], "get-jobs"))
    ipp = make_get_jobs(scale);
  else if (!strcmp(argv[1], "print-job"))
    ipp = make_print_job(scale);
  else
  {
    fprintf(stderr, "mkipp: Unknown message type \"%s\".\n", argv[1]);
    return (1);
  }

  if (ippWriteIO(&mem, (ipp_io_cb_t)mem_write, true, NULL, ipp) != IPP_STATE_DATA)
  {
    fputs("mkipp: Unable to encode message.\n", stderr);
    return (1);
  }

  if (!strcmp(argv[1], "print-job"))
  {
    // Append the document data that follows the request...
    unsigned char doc[4096];
    int i;

    for (i = 0; i < (int)sizeof(doc); i ++)
      doc[i] = (unsigned char)(i < 9 ? "%PDF-1.7\n"[i] : rng() & 255);

    mem_write(&mem, doc, sizeof(doc));
  }

  if ((fp = fopen(argv[2], "wb")) == NULL)
  {
    perror(argv[2]);
    return (1);
  }

  fwrite(mem.data, 1, mem.used, fp);
  fclose(fp);
  ippDelete(ipp);
  free(mem.data);

  return (0);
}
