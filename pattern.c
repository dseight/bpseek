#include "pattern.h"
#include "bitops.h"
#include "common.h"
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <assert.h>
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

#include <stdio.h>
#include <inttypes.h>

#ifdef _OPENMP
#include <omp.h>
#endif /* _OPENMP */

struct match {
    double ratio;
    off_t off;
    size_t len;
};

static size_t cache_line_size(void)
{
    static size_t line_size;

    /* Return saved value */
    if (line_size)
        return line_size;

#if defined(__APPLE__)
    size_t sizeof_line_size = sizeof(line_size);
    sysctlbyname("hw.cachelinesize", &line_size, &sizeof_line_size, 0, 0);
#else
    line_size = sysconf(_SC_LEVEL1_DCACHE_LINESIZE);
#endif

    return line_size;
}

static struct pattern *pattern_new(size_t max_size)
{
    _cleanup(pattern_free) struct pattern *pattern = NULL;
    /*
     * Allocate 2 extra cache lines around the required buffer,
     * so the mask alignment can match the data alignment.
     */
    size_t size = max_size + 2 * cache_line_size();

    pattern = calloc(1, sizeof(*pattern));
    if (!pattern)
        return NULL;

    pattern->buf = malloc(size);
    if (!pattern->buf)
        return NULL;

    return _steal_ptr(pattern);
}

void pattern_free(struct pattern *pattern)
{
    free(pattern->buf);
    free(pattern);
}

/**
 * Calculate ratio of varying bits to the size of the potential pattern.
 *
 * @param data: data to calculate ratio on
 * @param data_size: size of the data
 * @param pattern_size: size of the potential pattern
 * @param mask: where to store the "varying bits" mask, must have the
 *      same alignment as the data pointer.
 */
static double calc_ratio(const void *data,
                         size_t data_size,
                         size_t pattern_size,
                         void *mask)
{
    size_t chunks = data_size / pattern_size;
    uint64_t pattern_bits = pattern_size * 8;
    uint64_t varying_bits;

    memset(mask, 0, pattern_size);

    for (int i = 0; i < chunks - 1; i++)
        accumulate_xor_bufs(data, data + pattern_size, pattern_size, mask);

    varying_bits = popcount_buf(mask, pattern_size);

    return (double)varying_bits / (double)pattern_bits;
}

/**
 * Check if match "a" is better than the match "b".
 */
static bool match_is_better(struct match a, struct match b)
{
    if (a.ratio != b.ratio)
        return a.ratio < b.ratio;

    if (a.off != b.off)
        return a.off < b.off;

    return a.len < b.len;
}

static void pattern_scan_one(const void *data,
                             size_t data_size,
                             off_t off,
                             size_t size,
                             void *mask_buf,
                             struct match *best)
{
    uintptr_t data_addr = (uintptr_t)(data + off);
    off_t data_align = data_addr & (cache_line_size() - 1);
    /* Make mask ptr misaligned the same way as the data */
    void *mask = mask_buf + data_align;

    double ratio = calc_ratio(data + off, data_size - off, size, mask);

    struct match candidate = {
        .ratio = ratio,
        .off = off,
        .len = size,
    };

    // printf("ratio(%zu, %zu): %f\n", (size_t)off, size, ratio);

    if (match_is_better(candidate, *best))
        *best = candidate;
}

struct pattern *pattern_find(const void *data,
                             size_t data_size,
                             struct pattern_search_params *p)
{
    assert(p != NULL);
    assert(p->size_min <= data_size);
    assert(p->size_max <= data_size);
    /* step can only be 0 if min and max are the same */
    assert(p->size_step > 0 || p->size_min == p->size_max);
    assert(p->off_min >= 0);
    assert(p->off_max >= 0);
    assert(p->off_min < data_size);
    assert(p->off_max < data_size);
    assert(p->off_step >= 0);
    assert(p->off_step > 0 || p->off_min == p->off_max);

    uintptr_t data_addr;
    off_t data_align;
    struct pattern *pattern = pattern_new(p->size_max);
    struct match best_match = {
        .ratio = 1.0,
        .off = 0,
        .len = 0
    };

#ifdef _OPENMP
    size_t nthreads = omp_get_max_threads();
    size_t thread_buf_size = p->size_max + 2 * cache_line_size();
    _autofree void *buf = calloc(nthreads, thread_buf_size);
    /* deliberately don't check for NULL -- what can we do here anyway?? */

    #pragma omp parallel
    {
        struct match match = { 1.0, 0, 0 };
        void *mask_buf = buf + omp_get_thread_num() * thread_buf_size;

        #pragma omp for schedule(dynamic)
        for (off_t off = p->off_min; off <= p->off_max; off += p->off_step) {
            for (size_t size = p->size_min; size <= p->size_max; size += p->size_step) {
                pattern_scan_one(data, data_size, off, size, mask_buf, &match);
            }
        }

        #pragma omp critical
        {
            if (match_is_better(match, best_match))
                best_match = match;
        }
    }
#else
    for (off_t off = p->off_min; off <= p->off_max; off += p->off_step) {
        for (size_t size = p->size_min; size <= p->size_max; size += p->size_step) {
            pattern_scan_one(data, data_size, off, size, pattern->buf, &best_match);
        }
    }
#endif /* _OPENMP */

    pattern->off = best_match.off;
    pattern->len = best_match.len;

    data_addr = (uintptr_t)(data + pattern->off);
    data_align = data_addr & (cache_line_size() - 1);
    /* Make mask ptr misaligned the same way as the data */
    pattern->mask = pattern->buf + data_align;

    /* recalculate mask for the best match */
    calc_ratio(data + pattern->off, data_size - pattern->off,
               pattern->len, pattern->mask);

    return pattern;
}
