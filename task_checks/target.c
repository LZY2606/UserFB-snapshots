/* Target fixture for the miniz ZIP central/local preflight entry point.

   The cases are registered in three groups (normal, boundary, compatibility) and assert behavior
   with TASK_CHECK; task_review/driver.c supplies main(). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"
#include "task_review/check.h"

/* Public headers do not expose these ZIP record offsets; the fixture defines the few it needs. */
enum
{
    FIX_LDH_CRC32 = 14,
    FIX_LDH_FILENAME_LEN = 26,
    FIX_LDH_EXTRA_LEN = 28,
    FIX_DATA_DESCRIPTOR_ID = 0x08074B50
};

#define FIX_NONE UINT64_MAX

static mz_uint32 fix_read_le32(const unsigned char *p)
{
    return (mz_uint32)p[0] | ((mz_uint32)p[1] << 8) | ((mz_uint32)p[2] << 16) | ((mz_uint32)p[3] << 24);
}

static mz_uint32 crc_of(const void *p, size_t n)
{
    return (mz_uint32)mz_crc32(MZ_CRC32_INIT, (const mz_uint8 *)p, (mz_ulong)n);
}

static int writer_open(mz_zip_archive *pZip, mz_uint flags)
{
    mz_zip_zero_struct(pZip);
    return mz_zip_writer_init_heap_v2(pZip, 0, 0, flags);
}

static int writer_add(mz_zip_archive *pZip, const char *pName, const void *pData, size_t n)
{
    return mz_zip_writer_add_mem(pZip, pName, pData, n, MZ_NO_COMPRESSION);
}

static int writer_close(mz_zip_archive *pZip, void **ppBuf, size_t *pSize)
{
    if (!mz_zip_writer_finalize_heap_archive(pZip, ppBuf, pSize))
    {
        mz_zip_writer_end(pZip);
        return 0;
    }
    return mz_zip_writer_end(pZip);
}

static void set_limits(mz_zip_preflight_limits *pLimits, mz_uint32 entries, mz_uint64 declared, mz_uint32 details)
{
    pLimits->max_entries = entries;
    pLimits->max_declared_bytes = declared;
    pLimits->max_details = details;
}

static mz_uint64 local_record_offset(const void *pMem, size_t size, mz_uint index)
{
    mz_zip_archive reader;
    mz_zip_archive_file_stat stat;
    mz_uint64 ofs = FIX_NONE;

    mz_zip_zero_struct(&reader);
    if (!mz_zip_reader_init_mem(&reader, pMem, size, 0))
        return ofs;
    if (mz_zip_reader_file_stat(&reader, index, &stat))
        ofs = stat.m_local_header_ofs;
    mz_zip_reader_end(&reader);
    return ofs;
}

static mz_uint32 local_comp_size(const void *pMem, size_t size, mz_uint index)
{
    mz_zip_archive reader;
    mz_zip_archive_file_stat stat;
    mz_uint32 comp = 0;

    mz_zip_zero_struct(&reader);
    if (!mz_zip_reader_init_mem(&reader, pMem, size, 0))
        return 0;
    if (mz_zip_reader_file_stat(&reader, index, &stat))
        comp = (mz_uint32)stat.m_comp_size;
    mz_zip_reader_end(&reader);
    return comp;
}

static unsigned char *copy_bytes(const void *pSrc, size_t size)
{
    unsigned char *p = (unsigned char *)malloc(size ? size : 1);
    if (p)
        memcpy(p, pSrc, size);
    return p;
}

typedef struct
{
    const char *m_pData;
    size_t m_size;
} fix_stream;

static size_t stream_read_cb(void *pOpaque, mz_uint64 ofs, void *pBuf, size_t n)
{
    fix_stream *pStream = (fix_stream *)pOpaque;
    if (ofs >= pStream->m_size)
        return 0;
    if (n > pStream->m_size - (size_t)ofs)
        n = pStream->m_size - (size_t)ofs;
    memcpy(pBuf, pStream->m_pData + ofs, n);
    return n;
}

static size_t stream_read_cb(void *pOpaque, mz_uint64 ofs, void *pBuf, size_t n);

/* --------------------------------------------------------------------- normal */

static int case_normal_file_dir_empty(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    const char data[] = "hello";
    mz_zip_preflight_member rows[3] = {
        { "alpha.txt", 9, 'f', 5, 0 },
        { "dir/", 4, 'd', 0, 0 },
        { "empty.bin", 9, 'e', 0, 0 }
    };
    mz_zip_preflight_limits limits;
    mz_zip_preflight_detail details[4];
    mz_zip_preflight_report report;
    mz_zip_archive reader;
    mz_zip_archive_file_stat stat;

    rows[0].m_crc32 = crc_of(data, 5);
    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "alpha.txt", data, 5));
    TASK_CHECK(writer_add(&writer, "dir/", NULL, 0));
    TASK_CHECK(writer_add(&writer, "empty.bin", NULL, 0));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 3, 5, 8);
    memset(&report, 0, sizeof(report));
    report.m_details = details;
    TASK_CHECK(mz_zip_preflight_mem(buf, size, rows, 3, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_OK);
    TASK_CHECK(report.m_archive_entries == 3 && report.m_table_entries == 3);
    TASK_CHECK(report.m_checked_entries == 3);
    TASK_CHECK(report.m_declared_bytes == 5);
    TASK_CHECK(report.m_detail_count == 0);

    /* The same bytes still read as an ordinary archive with full query results. */
    mz_zip_zero_struct(&reader);
    TASK_CHECK(mz_zip_reader_init_mem(&reader, buf, size, 0));
    TASK_CHECK(mz_zip_reader_get_num_files(&reader) == 3);
    TASK_CHECK(mz_zip_reader_file_stat(&reader, 0, &stat));
    TASK_CHECK(strcmp(stat.m_filename, "alpha.txt") == 0 && stat.m_uncomp_size == 5);
    TASK_CHECK(mz_zip_reader_file_stat(&reader, 1, &stat));
    TASK_CHECK(strcmp(stat.m_filename, "dir/") == 0 && stat.m_is_directory);
    TASK_CHECK(mz_zip_reader_file_stat(&reader, 2, &stat));
    TASK_CHECK(strcmp(stat.m_filename, "empty.bin") == 0 && stat.m_uncomp_size == 0 && !stat.m_is_directory);
    TASK_CHECK(mz_zip_reader_end(&reader));

    mz_free(buf);
    return 0;
}

static int case_normal_long_name(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    char name[600];
    const char data[] = "payload";
    mz_zip_preflight_member row;
    mz_zip_preflight_limits limits;
    mz_zip_preflight_report report;
    mz_zip_archive reader;
    mz_zip_archive_file_stat stat;
    size_t i;

    for (i = 0; i < sizeof(name) - 1; ++i)
        name[i] = (char)('a' + (i % 26));
    name[sizeof(name) - 1] = '\0';

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, name, data, 7));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    row.m_name = name;
    row.m_name_size = strlen(name);
    row.m_kind = 'f';
    row.m_uncomp_size = 7;
    row.m_crc32 = crc_of(data, 7);

    set_limits(&limits, 1, 7, 4);
    memset(&report, 0, sizeof(report));
    TASK_CHECK(mz_zip_preflight_mem(buf, size, &row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_OK);
    TASK_CHECK(report.m_checked_entries == 1);

    /* mz_zip_reader_file_stat truncates its display name; that must not weaken the comparison. */
    mz_zip_zero_struct(&reader);
    TASK_CHECK(mz_zip_reader_init_mem(&reader, buf, size, 0));
    TASK_CHECK(mz_zip_reader_file_stat(&reader, 0, &stat));
    TASK_CHECK(strlen(stat.m_filename) < row.m_name_size);
    TASK_CHECK(mz_zip_reader_end(&reader));

    mz_free(buf);
    return 0;
}

static int case_normal_duplicate_name(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    const char a[] = "one";
    const char b[] = "two";
    mz_zip_preflight_member rows[2] = {
        { "dup.txt", 7, 'f', 3, 0 },
        { "dup.txt", 7, 'f', 3, 0 }
    };
    mz_zip_preflight_limits limits;
    mz_zip_preflight_detail details[2];
    mz_zip_preflight_report report;

    rows[0].m_crc32 = crc_of(a, 3);
    rows[1].m_crc32 = crc_of(b, 3);

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "dup.txt", a, 3));
    TASK_CHECK(writer_add(&writer, "dup.txt", b, 3));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 2, 6, 2);
    memset(&report, 0, sizeof(report));
    report.m_details = details;
    TASK_CHECK(!mz_zip_preflight_mem(buf, size, rows, 2, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_DUPLICATE_NAME);
    TASK_CHECK(report.m_archive_entries == 2);
    TASK_CHECK(report.m_duplicate_count == 1);
    TASK_CHECK(report.m_detail_count == 1);
    TASK_CHECK(details[0].m_file_index == 1);

    mz_free(buf);
    return 0;
}

static int case_normal_extra_member(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    const char data[] = "abc";
    mz_zip_preflight_limits limits;
    mz_zip_preflight_detail details[2];
    mz_zip_preflight_report report;

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "a.txt", data, 3));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 1, 3, 2);
    memset(&report, 0, sizeof(report));
    report.m_details = details;
    TASK_CHECK(!mz_zip_preflight_mem(buf, size, NULL, 0, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_ARCHIVE_EXTRA_MEMBER);
    TASK_CHECK(report.m_detail_count == 1);
    TASK_CHECK(strcmp(details[0].m_name, "a.txt") == 0);

    mz_free(buf);
    return 0;
}

static int case_normal_missing_member(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    const char data[] = "abc";
    mz_zip_preflight_member rows[2] = {
        { "a.txt", 5, 'f', 3, 0 },
        { "b.txt", 5, 'f', 0, 0 }
    };
    mz_zip_preflight_limits limits;
    mz_zip_preflight_detail details[2];
    mz_zip_preflight_report report;

    rows[0].m_crc32 = crc_of(data, 3);
    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "a.txt", data, 3));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 2, 3, 2);
    memset(&report, 0, sizeof(report));
    report.m_details = details;
    TASK_CHECK(!mz_zip_preflight_mem(buf, size, rows, 2, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_MEMBER_MISSING);
    TASK_CHECK(report.m_checked_entries == 1);
    TASK_CHECK(report.m_detail_count == 0);

    mz_free(buf);
    return 0;
}

static int case_normal_table_mismatch(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    const char data[] = "abc";
    mz_zip_preflight_member row;
    mz_zip_preflight_limits limits;
    mz_zip_preflight_detail details[2];
    mz_zip_preflight_report report;
    mz_zip_preflight_member dir_row;
    mz_zip_archive writer2;
    void *buf2 = NULL;
    size_t size2 = 0;

    row.m_name = "a.txt";
    row.m_name_size = 5;
    row.m_kind = 'f';
    row.m_uncomp_size = 3;
    row.m_crc32 = crc_of(data, 3) ^ 1U;

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "a.txt", data, 3));
    TASK_CHECK(writer_close(&writer, &buf, &size));
    set_limits(&limits, 1, 3, 2);
    memset(&report, 0, sizeof(report));
    report.m_details = details;
    TASK_CHECK(!mz_zip_preflight_mem(buf, size, &row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_MEMBER_MISMATCH);
    TASK_CHECK(report.m_detail_count == 1);
    TASK_CHECK(details[0].m_central_crc32 == crc_of(data, 3));
    mz_free(buf);

    /* A directory entry paired with a file row is a category mismatch, not a header mismatch. */
    dir_row.m_name = "d/";
    dir_row.m_name_size = 2;
    dir_row.m_kind = 'f';
    dir_row.m_uncomp_size = 0;
    dir_row.m_crc32 = 0;
    TASK_CHECK(writer_open(&writer2, 0));
    TASK_CHECK(writer_add(&writer2, "d/", NULL, 0));
    TASK_CHECK(writer_close(&writer2, &buf2, &size2));
    set_limits(&limits, 1, 0, 2);
    memset(&report, 0, sizeof(report));
    report.m_details = details;
    TASK_CHECK(!mz_zip_preflight_mem(buf2, size2, &dir_row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_MEMBER_MISMATCH);
    mz_free(buf2);
    return 0;
}

static int case_normal_zip64(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    const char data[] = "zip64-data";
    mz_zip_preflight_member rows[3] = {
        { "z64.txt", 7, 'f', 10, 0 },
        { "z64dir/", 7, 'd', 0, 0 },
        { "z64empty", 8, 'e', 0, 0 }
    };
    mz_zip_preflight_limits limits;
    mz_zip_preflight_report report;
    mz_zip_archive reader;

    rows[0].m_crc32 = crc_of(data, 10);
    TASK_CHECK(writer_open(&writer, MZ_ZIP_FLAG_WRITE_ZIP64));
    TASK_CHECK(writer_add(&writer, "z64.txt", data, 10));
    TASK_CHECK(writer_add(&writer, "z64dir/", NULL, 0));
    TASK_CHECK(writer_add(&writer, "z64empty", NULL, 0));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 3, 10, 4);
    memset(&report, 0, sizeof(report));
    TASK_CHECK(mz_zip_preflight_mem(buf, size, rows, 3, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_OK);
    TASK_CHECK(report.m_checked_entries == 3);

    mz_zip_zero_struct(&reader);
    TASK_CHECK(mz_zip_reader_init_mem(&reader, buf, size, 0));
    TASK_CHECK(mz_zip_is_zip64(&reader));
    TASK_CHECK(mz_zip_reader_end(&reader));

    mz_free(buf);
    return 0;
}

static int case_normal_budgets(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    const char data[] = "five!";
    mz_zip_preflight_member row;
    mz_zip_preflight_limits limits;
    mz_zip_preflight_report report;

    row.m_name = "b.bin";
    row.m_name_size = 5;
    row.m_kind = 'f';
    row.m_uncomp_size = 5;
    row.m_crc32 = crc_of(data, 5);

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "b.bin", data, 5));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 1, 5, 2);
    memset(&report, 0, sizeof(report));
    TASK_CHECK(mz_zip_preflight_mem(buf, size, &row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_OK);

    set_limits(&limits, 0, 5, 2);
    memset(&report, 0, sizeof(report));
    TASK_CHECK(!mz_zip_preflight_mem(buf, size, &row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_LIMIT_EXCEEDED);

    set_limits(&limits, 1, 4, 2);
    memset(&report, 0, sizeof(report));
    TASK_CHECK(!mz_zip_preflight_mem(buf, size, &row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_LIMIT_EXCEEDED);
    TASK_CHECK(report.m_declared_bytes <= 5);

    mz_free(buf);
    return 0;
}

/* ------------------------------------------------------------------- boundary */

static int case_boundary_exact_limits(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    const char data[] = "hello";
    mz_zip_preflight_member rows[3] = {
        { "alpha.txt", 9, 'f', 5, 0 },
        { "dir/", 4, 'd', 0, 0 },
        { "empty.bin", 9, 'e', 0, 0 }
    };
    mz_zip_preflight_limits limits;
    mz_zip_preflight_report report;

    rows[0].m_crc32 = crc_of(data, 5);
    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "alpha.txt", data, 5));
    TASK_CHECK(writer_add(&writer, "dir/", NULL, 0));
    TASK_CHECK(writer_add(&writer, "empty.bin", NULL, 0));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 3, 5, 0);
    memset(&report, 0, sizeof(report));
    report.m_details = NULL;
    TASK_CHECK(mz_zip_preflight_mem(buf, size, rows, 3, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_OK);
    TASK_CHECK(report.m_detail_capacity == 0 && report.m_detail_count == 0);

    mz_free(buf);
    return 0;
}

static int case_boundary_long_prefix_not_equal(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    char archive_name[600];
    char table_name[600];
    const char data[] = "abc";
    mz_zip_preflight_member row;
    mz_zip_preflight_limits limits;
    mz_zip_preflight_detail details[2];
    mz_zip_preflight_report report;
    size_t i;

    for (i = 0; i < sizeof(archive_name) - 1; ++i)
        archive_name[i] = table_name[i] = (char)('a' + (i % 26));
    archive_name[sizeof(archive_name) - 1] = '\0';
    table_name[sizeof(table_name) - 1] = '\0';
    /* Differ only in the final byte, beyond the 512-byte display-name cap. */
    archive_name[598] = 'X';
    table_name[598] = 'Y';

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, archive_name, data, 3));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    row.m_name = table_name;
    row.m_name_size = 599;
    row.m_kind = 'f';
    row.m_uncomp_size = 3;
    row.m_crc32 = crc_of(data, 3);

    set_limits(&limits, 1, 3, 2);
    memset(&report, 0, sizeof(report));
    report.m_details = details;
    TASK_CHECK(!mz_zip_preflight_mem(buf, size, &row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_ARCHIVE_EXTRA_MEMBER);

    /* The same prefix but an equal final byte matches. */
    table_name[598] = 'X';
    memset(&report, 0, sizeof(report));
    TASK_CHECK(mz_zip_preflight_mem(buf, size, &row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_OK);

    mz_free(buf);
    return 0;
}

static int case_boundary_local_header_crc(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    unsigned char *pMut;
    const char data[] = "header-body";
    mz_zip_preflight_member row;
    mz_zip_preflight_limits limits;
    mz_zip_preflight_detail details[2];
    mz_zip_preflight_report report;
    mz_uint64 lofs;
    MZ_TIME_T tm = 0;
    fix_stream stream;

    stream.m_pData = data;
    stream.m_size = 11;

    row.m_name = "h.bin";
    row.m_name_size = 5;
    row.m_kind = 'f';
    row.m_uncomp_size = 11;
    row.m_crc32 = crc_of(data, 11);

    /* MZ_ZIP_FLAG_WRITE_HEADER_SET_SIZE makes the writer back-patch the real CRC and sizes into the local
       header, and the descriptor bit stays clear. That gives the preflight a genuine local-field comparison. */
    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(mz_zip_writer_add_read_buf_callback(&writer, "h.bin", stream_read_cb, &stream, 11, &tm, NULL, 0,
                                                   MZ_NO_COMPRESSION | MZ_ZIP_FLAG_WRITE_HEADER_SET_SIZE, NULL, 0, NULL, 0));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    lofs = local_record_offset(buf, size, 0);
    TASK_CHECK(lofs != FIX_NONE);
    pMut = copy_bytes(buf, size);
    TASK_CHECK(pMut != NULL);
    {
        mz_uint32 crc = fix_read_le32(pMut + lofs + FIX_LDH_CRC32);
        TASK_CHECK(crc == row.m_crc32);
        pMut[lofs + FIX_LDH_CRC32] = (unsigned char)(crc ^ 1U);
    }

    set_limits(&limits, 1, 11, 2);
    memset(&report, 0, sizeof(report));
    report.m_details = details;
    TASK_CHECK(!mz_zip_preflight_mem(pMut, size, &row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_HEADER_MISMATCH);
    TASK_CHECK(report.m_detail_count == 1);
    TASK_CHECK(details[0].m_both == 1);
    TASK_CHECK(details[0].m_central_source == 1 && details[0].m_local_source == 1);

    free(pMut);
    mz_free(buf);
    return 0;
}

static int case_boundary_descriptor_crc(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    unsigned char *pMut;
    const char data[] = "descriptor-body";
    mz_zip_preflight_member row;
    mz_zip_preflight_limits limits;
    mz_zip_preflight_report report;
    mz_uint64 lofs, desc_ofs;
    mz_uint32 name_len, extra_len, comp;

    row.m_name = "dsc.bin";
    row.m_name_size = 7;
    row.m_kind = 'f';
    row.m_uncomp_size = 15;
    row.m_crc32 = crc_of(data, 15);

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "dsc.bin", data, 15));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    lofs = local_record_offset(buf, size, 0);
    TASK_CHECK(lofs != FIX_NONE);
    name_len = (mz_uint32)((unsigned char *)buf)[lofs + FIX_LDH_FILENAME_LEN] |
               ((mz_uint32)((unsigned char *)buf)[lofs + FIX_LDH_FILENAME_LEN + 1] << 8);
    extra_len = (mz_uint32)((unsigned char *)buf)[lofs + FIX_LDH_EXTRA_LEN] |
                ((mz_uint32)((unsigned char *)buf)[lofs + FIX_LDH_EXTRA_LEN + 1] << 8);
    comp = local_comp_size(buf, size, 0);

    desc_ofs = lofs + 30 + name_len + extra_len + comp;
    TASK_CHECK(desc_ofs + 16 <= size);
    pMut = copy_bytes(buf, size);
    TASK_CHECK(pMut != NULL);
    /* The miniz writer emits the optional descriptor id followed by CRC, compressed size, uncompressed size. */
    TASK_CHECK(fix_read_le32(pMut + desc_ofs) == FIX_DATA_DESCRIPTOR_ID);
    {
        mz_uint32 crc = fix_read_le32(pMut + desc_ofs + 4);
        pMut[desc_ofs + 4] = (unsigned char)(crc ^ 1U);
    }

    set_limits(&limits, 1, 15, 2);
    memset(&report, 0, sizeof(report));
    TASK_CHECK(!mz_zip_preflight_mem(pMut, size, &row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_HEADER_MISMATCH);

    free(pMut);
    mz_free(buf);
    return 0;
}

static int case_boundary_empty_archive(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    mz_zip_preflight_limits limits;
    mz_zip_preflight_report report;

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 0, 0, 2);
    memset(&report, 0, sizeof(report));
    TASK_CHECK(mz_zip_preflight_mem(buf, size, NULL, 0, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_OK);
    TASK_CHECK(report.m_archive_entries == 0 && report.m_checked_entries == 0);
    TASK_CHECK(report.m_declared_bytes == 0);

    mz_free(buf);
    return 0;
}

static int case_boundary_zero_declared_budget(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    mz_zip_preflight_member rows[2] = {
        { "d/", 2, 'd', 0, 0 },
        { "e", 1, 'e', 0, 0 }
    };
    mz_zip_preflight_limits limits;
    mz_zip_preflight_report report;

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "d/", NULL, 0));
    TASK_CHECK(writer_add(&writer, "e", NULL, 0));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 2, 0, 2);
    memset(&report, 0, sizeof(report));
    TASK_CHECK(mz_zip_preflight_mem(buf, size, rows, 2, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_OK);
    TASK_CHECK(report.m_declared_bytes == 0);

    mz_free(buf);
    return 0;
}

static int case_boundary_detail_cap(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    unsigned char *pMut;
    const char data[] = "abc";
    mz_zip_preflight_member row;
    mz_zip_preflight_limits limits;
    mz_zip_preflight_detail details[4];
    mz_zip_preflight_report report;
    mz_uint64 lofs;
    mz_uint32 name_len, extra_len, comp, desc_ofs;

    row.m_name = "cap.bin";
    row.m_name_size = 7;
    row.m_kind = 'f';
    row.m_uncomp_size = 3;
    row.m_crc32 = crc_of(data, 3);

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "cap.bin", data, 3));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    lofs = local_record_offset(buf, size, 0);
    TASK_CHECK(lofs != FIX_NONE);
    name_len = (mz_uint32)((unsigned char *)buf)[lofs + FIX_LDH_FILENAME_LEN] |
               ((mz_uint32)((unsigned char *)buf)[lofs + FIX_LDH_FILENAME_LEN + 1] << 8);
    extra_len = (mz_uint32)((unsigned char *)buf)[lofs + FIX_LDH_EXTRA_LEN] |
                ((mz_uint32)((unsigned char *)buf)[lofs + FIX_LDH_EXTRA_LEN + 1] << 8);
    comp = local_comp_size(buf, size, 0);
    desc_ofs = (mz_uint32)(lofs + 30 + name_len + extra_len + comp);
    TASK_CHECK(desc_ofs + 8 <= size);

    pMut = copy_bytes(buf, size);
    TASK_CHECK(pMut != NULL);
    {
        mz_uint32 crc = fix_read_le32(pMut + desc_ofs + 4);
        pMut[desc_ofs + 4] = (unsigned char)(crc ^ 1U);
    }

    set_limits(&limits, 1, 3, 1);
    memset(&report, 0, sizeof(report));
    report.m_details = details;
    TASK_CHECK(!mz_zip_preflight_mem(pMut, size, &row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_HEADER_MISMATCH);
    TASK_CHECK(report.m_detail_capacity == 1);
    TASK_CHECK(report.m_detail_count == 1);

    free(pMut);
    mz_free(buf);
    return 0;
}

/* -------------------------------------------------------------- compatibility */

static int case_compat_report_null(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    const char data[] = "abc";
    mz_zip_preflight_member row;
    mz_zip_preflight_limits limits;

    row.m_name = "n.bin";
    row.m_name_size = 5;
    row.m_kind = 'f';
    row.m_uncomp_size = 3;
    row.m_crc32 = crc_of(data, 3);

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "n.bin", data, 3));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 1, 3, 4);
    TASK_CHECK(mz_zip_preflight_mem(buf, size, &row, 1, &limits, NULL));
    TASK_CHECK(!mz_zip_preflight_mem(buf, size, NULL, 0, &limits, NULL));

    mz_free(buf);
    return 0;
}

static int case_compat_pure_memory_dual_mismatch(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    unsigned char *pMut, *pOriginal, *pSnapshot;
    const char data[] = "metadata-only";
    mz_zip_preflight_member row;
    mz_zip_preflight_limits limits;
    mz_zip_preflight_detail details[2];
    mz_zip_preflight_report report;
    mz_zip_archive reader;
    mz_zip_archive_file_stat stat;
    mz_uint64 lofs;
    mz_uint32 name_len, extra_len, comp, desc_ofs;

    row.m_name = "meta.bin";
    row.m_name_size = 8;
    row.m_kind = 'f';
    row.m_uncomp_size = 13;
    row.m_crc32 = crc_of(data, 13);

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "meta.bin", data, 13));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    pOriginal = copy_bytes(buf, size);
    pMut = copy_bytes(buf, size);
    TASK_CHECK(pOriginal != NULL && pMut != NULL);

    lofs = local_record_offset(pMut, size, 0);
    TASK_CHECK(lofs != FIX_NONE);
    name_len = (mz_uint32)pMut[lofs + FIX_LDH_FILENAME_LEN] | ((mz_uint32)pMut[lofs + FIX_LDH_FILENAME_LEN + 1] << 8);
    extra_len = (mz_uint32)pMut[lofs + FIX_LDH_EXTRA_LEN] | ((mz_uint32)pMut[lofs + FIX_LDH_EXTRA_LEN + 1] << 8);
    comp = local_comp_size(pMut, size, 0);
    desc_ofs = (mz_uint32)(lofs + 30 + name_len + extra_len + comp);
    TASK_CHECK(desc_ofs + 16 <= size);
    {
        mz_uint32 crc = fix_read_le32(pMut + desc_ofs + 4);
        pMut[desc_ofs + 4] = (unsigned char)(crc ^ 1U);
    }

    /* Snapshot the deliberately corrupted bytes so a later comparison proves preflight did not alter them. */
    pSnapshot = copy_bytes(pMut, size);
    TASK_CHECK(pSnapshot != NULL);

    /* miniz's own central-versus-local validation must also reject this fixture. */
    mz_zip_zero_struct(&reader);
    TASK_CHECK(mz_zip_reader_init_mem(&reader, pMut, size, 0));
    TASK_CHECK(!mz_zip_validate_file(&reader, 0, MZ_ZIP_FLAG_VALIDATE_HEADERS_ONLY));
    TASK_CHECK(mz_zip_get_last_error(&reader) == MZ_ZIP_VALIDATION_FAILED);
    TASK_CHECK(mz_zip_reader_file_stat(&reader, 0, &stat));
    TASK_CHECK(strcmp(stat.m_filename, "meta.bin") == 0);
    TASK_CHECK(mz_zip_reader_end(&reader));

    set_limits(&limits, 1, 13, 2);
    memset(&report, 0, sizeof(report));
    report.m_details = details;
    TASK_CHECK(!mz_zip_preflight_mem(pMut, size, &row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_HEADER_MISMATCH);
    TASK_CHECK(report.m_archive_entries == 1);

    /* Preflight is memory-only: those corrupted input bytes are unchanged and no output was produced. */
    TASK_CHECK(memcmp(pMut, pSnapshot, size) == 0);

    mz_zip_zero_struct(&reader);
    TASK_CHECK(mz_zip_reader_init_mem(&reader, pMut, size, 0));
    TASK_CHECK(mz_zip_reader_get_num_files(&reader) == 1);
    TASK_CHECK(mz_zip_reader_file_stat(&reader, 0, &stat));
    TASK_CHECK(strcmp(stat.m_filename, "meta.bin") == 0);
    TASK_CHECK(mz_zip_reader_end(&reader));

    free(pOriginal);
    free(pSnapshot);
    free(pMut);
    mz_free(buf);
    return 0;
}

static int case_compat_reader_state_untouched(void)
{
    mz_zip_archive writer;
    mz_zip_archive reader;
    void *buf = NULL;
    size_t size = 0;
    const char data[] = "abc";
    mz_zip_preflight_member row;
    mz_zip_preflight_limits limits;
    mz_zip_preflight_report report;
    mz_zip_archive_file_stat stat;
    mz_zip_error before, after;
    mz_uint before_count, after_count;

    row.m_name = "r.bin";
    row.m_name_size = 5;
    row.m_kind = 'f';
    row.m_uncomp_size = 3;
    row.m_crc32 = crc_of(data, 3);

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "r.bin", data, 3));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    mz_zip_zero_struct(&reader);
    TASK_CHECK(mz_zip_reader_init_mem(&reader, buf, size, 0));
    TASK_CHECK(mz_zip_reader_get_num_files(&reader) == 1);
    TASK_CHECK(mz_zip_reader_file_stat(&reader, 0, &stat));
    TASK_CHECK(strcmp(stat.m_filename, "r.bin") == 0 && stat.m_uncomp_size == 3);

    /* Deliberately put the reader into an error state via an out-of-range query. */
    TASK_CHECK(!mz_zip_reader_file_stat(&reader, 99, &stat));
    before = mz_zip_peek_last_error(&reader);
    TASK_CHECK(before == MZ_ZIP_INVALID_PARAMETER);
    before_count = mz_zip_reader_get_num_files(&reader);

    set_limits(&limits, 1, 3, 2);
    memset(&report, 0, sizeof(report));
    TASK_CHECK(mz_zip_preflight_mem(buf, size, &row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_OK);

    /* peek (unlike get) does not clear the error, so this compares the preserved reader state. */
    after = mz_zip_peek_last_error(&reader);
    after_count = mz_zip_reader_get_num_files(&reader);
    TASK_CHECK(before == after);
    TASK_CHECK(before_count == after_count);
    TASK_CHECK(mz_zip_reader_file_stat(&reader, 0, &stat));
    TASK_CHECK(strcmp(stat.m_filename, "r.bin") == 0 && stat.m_uncomp_size == 3);

    TASK_CHECK(mz_zip_reader_end(&reader));
    mz_free(buf);
    return 0;
}


static int case_compat_streaming_descriptor(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    const char data[] = "streamed-descriptor";
    mz_zip_preflight_member row;
    mz_zip_preflight_limits limits;
    mz_zip_preflight_report report;
    MZ_TIME_T tm = 0;
    fix_stream stream;

    stream.m_pData = data;
    stream.m_size = 19;

    row.m_name = "stream.bin";
    row.m_name_size = 10;
    row.m_kind = 'f';
    row.m_uncomp_size = 19;
    row.m_crc32 = crc_of(data, 19);

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(mz_zip_writer_add_read_buf_callback(&writer, "stream.bin", stream_read_cb, &stream, 19, &tm, NULL, 0,
                                                   MZ_NO_COMPRESSION, NULL, 0, NULL, 0));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 1, 19, 4);
    memset(&report, 0, sizeof(report));
    TASK_CHECK(mz_zip_preflight_mem(buf, size, &row, 1, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_OK);
    TASK_CHECK(report.m_checked_entries == 1);

    mz_free(buf);
    return 0;
}

static int case_compat_case_insensitive_duplicate(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    const char data[] = "abc";
    mz_zip_preflight_member rows[2] = {
        { "Mix.TXT", 7, 'f', 3, 0 },
        { "mix.txt", 7, 'f', 3, 0 }
    };
    mz_zip_preflight_limits limits;
    mz_zip_preflight_report report;

    rows[0].m_crc32 = rows[1].m_crc32 = crc_of(data, 3);
    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "Mix.TXT", data, 3));
    TASK_CHECK(writer_add(&writer, "mix.txt", data, 3));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 2, 6, 2);
    memset(&report, 0, sizeof(report));
    TASK_CHECK(!mz_zip_preflight_mem(buf, size, rows, 2, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_DUPLICATE_NAME);

    mz_free(buf);
    return 0;
}

static int case_compat_empty_and_directory_headers_checked(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    unsigned char *pMut;
    mz_zip_preflight_member rows[2] = {
        { "ed/", 3, 'd', 0, 0 },
        { "ee", 2, 'e', 0, 0 }
    };
    mz_zip_preflight_limits limits;
    mz_zip_preflight_detail details[2];
    mz_zip_preflight_report report;
    mz_uint64 dir_ofs, empty_ofs;

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "ed/", NULL, 0));
    TASK_CHECK(writer_add(&writer, "ee", NULL, 0));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 2, 0, 2);
    memset(&report, 0, sizeof(report));
    TASK_CHECK(mz_zip_preflight_mem(buf, size, rows, 2, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_OK);

    /* Corrupt the local name of the directory record: even a directory must have its local header checked. */
    dir_ofs = local_record_offset(buf, size, 0);
    empty_ofs = local_record_offset(buf, size, 1);
    TASK_CHECK(dir_ofs != FIX_NONE && empty_ofs != FIX_NONE);
    pMut = copy_bytes(buf, size);
    TASK_CHECK(pMut != NULL);
    pMut[dir_ofs + 30] = 'X';

    memset(&report, 0, sizeof(report));
    report.m_details = details;
    TASK_CHECK(!mz_zip_preflight_mem(pMut, size, rows, 2, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_HEADER_MISMATCH);
    free(pMut);

    /* Corrupt the local name of the zero-byte record; it must be checked as well. */
    pMut = copy_bytes(buf, size);
    TASK_CHECK(pMut != NULL);
    pMut[empty_ofs + 30] = 'Z';
    memset(&report, 0, sizeof(report));
    TASK_CHECK(!mz_zip_preflight_mem(pMut, size, rows, 2, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_HEADER_MISMATCH);
    free(pMut);

    mz_free(buf);
    return 0;
}

static int case_compat_truncated_input(void)
{
    mz_zip_archive writer;
    void *buf = NULL;
    size_t size = 0;
    const char data[] = "abc";
    mz_zip_preflight_limits limits;
    mz_zip_preflight_report report;

    TASK_CHECK(writer_open(&writer, 0));
    TASK_CHECK(writer_add(&writer, "t.bin", data, 3));
    TASK_CHECK(writer_close(&writer, &buf, &size));

    set_limits(&limits, 1, 3, 2);
    memset(&report, 0, sizeof(report));
    /* A byte count that cannot hold the archive yields a read error, never a confirmed status. */
    TASK_CHECK(!mz_zip_preflight_mem(buf, size / 2, NULL, 0, &limits, &report));
    TASK_CHECK(report.m_status == MZ_ZIP_PREFLIGHT_READ_ERROR);
    TASK_CHECK(!mz_zip_preflight_mem(buf, size / 2, NULL, 0, &limits, NULL));

    mz_free(buf);
    return 0;
}

/* ----------------------------------------------------------------- registration */

const struct task_case task_cases[] = {
    { "normal", "file_dir_empty", case_normal_file_dir_empty },
    { "normal", "long_name", case_normal_long_name },
    { "normal", "duplicate_name", case_normal_duplicate_name },
    { "normal", "extra_member", case_normal_extra_member },
    { "normal", "missing_member", case_normal_missing_member },
    { "normal", "table_mismatch", case_normal_table_mismatch },
    { "normal", "zip64", case_normal_zip64 },
    { "normal", "budgets", case_normal_budgets },

    { "boundary", "exact_limits", case_boundary_exact_limits },
    { "boundary", "long_prefix_not_equal", case_boundary_long_prefix_not_equal },
    { "boundary", "local_header_crc", case_boundary_local_header_crc },
    { "boundary", "descriptor_crc", case_boundary_descriptor_crc },
    { "boundary", "empty_archive", case_boundary_empty_archive },
    { "boundary", "zero_declared_budget", case_boundary_zero_declared_budget },
    { "boundary", "detail_cap", case_boundary_detail_cap },

    { "compatibility", "report_null", case_compat_report_null },
    { "compatibility", "pure_memory_dual_mismatch", case_compat_pure_memory_dual_mismatch },
    { "compatibility", "reader_state_untouched", case_compat_reader_state_untouched },
    { "compatibility", "streaming_descriptor", case_compat_streaming_descriptor },
    { "compatibility", "case_insensitive_duplicate", case_compat_case_insensitive_duplicate },
    { "compatibility", "empty_and_directory_headers_checked", case_compat_empty_and_directory_headers_checked },
    { "compatibility", "truncated_input", case_compat_truncated_input }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
