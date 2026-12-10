#include <assert.h>
#include <limits.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include "jv.h"
#include "jv_alloc.h"
#include "jv_private.h"

// making this static verbose function here
// until we introduce a less confusing naming scheme
// of jv_* API with regards to the memory management
static double jv_number_get_value_and_consume(jv number) {
  double value = jv_number_value(number);
  jv_free(number);
  return value;
}

#ifndef MAX_CMP_DEPTH
#define MAX_CMP_DEPTH (10000)
#endif

struct sort_cmp_state {
  int too_deep;
};

#ifdef _MSC_VER
static __declspec(thread) struct sort_cmp_state sort_cmp_state;
#else
#ifdef HAVE___THREAD
static __thread struct sort_cmp_state sort_cmp_state;
#else
static struct sort_cmp_state sort_cmp_state;
#endif
#endif

static jv parse_slice(jv j, jv slice, int* pstart, int* pend) {
  // Array slices
  jv start_jv = jv_object_get(jv_copy(slice), jv_string("start"));
  jv end_jv = jv_object_get(slice, jv_string("end"));
  if (jv_get_kind(start_jv) == JV_KIND_NULL) {
    jv_free(start_jv);
    start_jv = jv_number(0);
  }
  int len;
  if (jv_get_kind(j) == JV_KIND_ARRAY) {
    len = jv_array_length(j);
  } else if (jv_get_kind(j) == JV_KIND_STRING) {
    len = jv_string_length_codepoints(j);
  } else {
    /*
     * XXX This should be dead code because callers shouldn't call this
     * function if `j' is neither an array nor a string.
     */
    jv_free(j);
    jv_free(start_jv);
    jv_free(end_jv);
    return jv_invalid_with_msg(jv_string("Only arrays and strings can be sliced"));
  }
  if (jv_get_kind(end_jv) == JV_KIND_NULL) {
    jv_free(end_jv);
    end_jv = jv_number(len);
  }
  if (jv_get_kind(start_jv) != JV_KIND_NUMBER ||
      jv_get_kind(end_jv) != JV_KIND_NUMBER) {
    jv_free(start_jv);
    jv_free(end_jv);
    return jv_invalid_with_msg(jv_string("Array/string slice indices must be integers"));
  }

  double dstart = jv_number_value(start_jv);
  double dend = jv_number_value(end_jv);
  int start, end;

  jv_free(start_jv);
  jv_free(end_jv);
  if (isnan(dstart)) dstart = 0;
  if (dstart < 0)    dstart += len;
  if (dstart < 0)    dstart = 0;
  if (dstart > len)  dstart = len;
  start = dstart > INT_MAX ? INT_MAX : (int)dstart; // Rounds down

  if (isnan(dend))   dend = len;
  if (dend < 0)      dend += len;
  if (dend < 0)      dend  = start;
  end = dend > INT_MAX ? INT_MAX : (int)dend;
  if (end > len)     end = len;
  if (end < len)     end += end < dend ? 1 : 0; // We round start down
                                                // but round end up

  if (end < start) end = start;
  assert(0 <= start && start <= end && end <= len);
  *pstart = start;
  *pend = end;
  return jv_true();
}

jv jv_get(jv t, jv k) {
  jv v;
  if (jv_get_kind(t) == JV_KIND_OBJECT && jv_get_kind(k) == JV_KIND_STRING) {
    v = jv_object_get(t, k);
    if (!jv_is_valid(v)) {
      jv_free(v);
      v = jv_null();
    }
  } else if (jv_get_kind(t) == JV_KIND_ARRAY && jv_get_kind(k) == JV_KIND_NUMBER) {
    if (jvp_number_is_nan(k)) {
      jv_free(t);
      v = jv_null();
    } else {
      double didx = jv_number_value(k);
      if (didx < INT_MIN) didx = INT_MIN;
      if (didx > INT_MAX) didx = INT_MAX;
      int idx = (int)didx;
      if (idx < 0)
        idx += jv_array_length(jv_copy(t));
      v = jv_array_get(t, idx);
      if (!jv_is_valid(v)) {
        jv_free(v);
        v = jv_null();
      }
    }
    jv_free(k);
  } else if (jv_get_kind(t) == JV_KIND_ARRAY && jv_get_kind(k) == JV_KIND_OBJECT) {
    int start, end;
    jv e = parse_slice(jv_copy(t), k, &start, &end);
    if (jv_get_kind(e) == JV_KIND_TRUE) {
      v = jv_array_slice(t, start, end);
    } else {
      jv_free(t);
      v = e;
    }
  } else if (jv_get_kind(t) == JV_KIND_STRING && jv_get_kind(k) == JV_KIND_OBJECT) {
    int start, end;
    jv e = parse_slice(jv_copy(t), k, &start, &end);
    if (jv_get_kind(e) == JV_KIND_TRUE) {
      v = jv_string_slice(t, start, end);
    } else {
      jv_free(t);
      v = e;
    }
  } else if (jv_get_kind(t) == JV_KIND_ARRAY && jv_get_kind(k) == JV_KIND_ARRAY) {
    v = jv_array_indexes(t, k);
  } else if (jv_get_kind(t) == JV_KIND_NULL &&
             (jv_get_kind(k) == JV_KIND_STRING ||
              jv_get_kind(k) == JV_KIND_NUMBER ||
              jv_get_kind(k) == JV_KIND_OBJECT)) {
    jv_free(t);
    jv_free(k);
    v = jv_null();
  } else {
    char errbuf[30];
    v = jv_invalid_with_msg(jv_string_fmt(
          "Cannot index %s with %s (%s)",
          jv_kind_name(jv_get_kind(t)),
          jv_kind_name(jv_get_kind(k)),
          jv_dump_string_trunc(jv_copy(k), errbuf, sizeof(errbuf))));
    jv_free(t);
    jv_free(k);
  }
  return v;
}

jv jv_set(jv t, jv k, jv v) {
  if (!jv_is_valid(v)) {
    jv_free(t);
    jv_free(k);
    return v;
  }
  int isnull = jv_get_kind(t) == JV_KIND_NULL;
  if (jv_get_kind(k) == JV_KIND_STRING &&
      (jv_get_kind(t) == JV_KIND_OBJECT || isnull)) {
    if (isnull) t = jv_object();
    t = jv_object_set(t, k, v);
  } else if (jv_get_kind(k) == JV_KIND_NUMBER &&
             (jv_get_kind(t) == JV_KIND_ARRAY || isnull)) {
    if (jvp_number_is_nan(k)) {
      jv_free(t);
      jv_free(k);
      jv_free(v);
      t = jv_invalid_with_msg(jv_string("Cannot set array element at NaN index"));
    } else {
      double didx = jv_number_value(k);
      if (didx < INT_MIN) didx = INT_MIN;
      if (didx > INT_MAX) didx = INT_MAX;
      if (isnull) t = jv_array();
      t = jv_array_set(t, (int)didx, v);
      jv_free(k);
    }
  } else if (jv_get_kind(k) == JV_KIND_OBJECT &&
             (jv_get_kind(t) == JV_KIND_ARRAY || isnull)) {
    if (isnull) t = jv_array();
    int start, end;
    jv e = parse_slice(jv_copy(t), k, &start, &end);
    if (jv_get_kind(e) == JV_KIND_TRUE) {
      if (jv_get_kind(v) == JV_KIND_ARRAY) {
        int array_len = jv_array_length(jv_copy(t));
        assert(0 <= start && start <= end && end <= array_len);
        int slice_len = end - start;
        int insert_len = jv_array_length(jv_copy(v));
        if (slice_len < insert_len) {
          // array is growing
          int shift = insert_len - slice_len;
          for (int i = array_len - 1; i >= end && jv_is_valid(t); i--) {
            t = jv_array_set(t, i + shift, jv_array_get(jv_copy(t), i));
          }
        } else if (slice_len > insert_len) {
          // array is shrinking
          int shift = slice_len - insert_len;
          for (int i = end; i < array_len && jv_is_valid(t); i++) {
            t = jv_array_set(t, i - shift, jv_array_get(jv_copy(t), i));
          }
          if (jv_is_valid(t))
            t = jv_array_slice(t, 0, array_len - shift);
        }
        for (int i = 0; i < insert_len && jv_is_valid(t); i++) {
          t = jv_array_set(t, start + i, jv_array_get(jv_copy(v), i));
        }
        jv_free(v);
      } else {
        jv_free(t);
        jv_free(v);
        t = jv_invalid_with_msg(jv_string_fmt("A slice of an array can only be assigned another array"));
      }
    } else {
      jv_free(t);
      jv_free(v);
      t = e;
    }
  } else if (jv_get_kind(k) == JV_KIND_OBJECT && jv_get_kind(t) == JV_KIND_STRING) {
    jv_free(t);
    jv_free(k);
    jv_free(v);
    /* Well, why not?  We should implement this... */
    t = jv_invalid_with_msg(jv_string_fmt("Cannot update string slices"));
  } else {
    jv err = jv_invalid_with_msg(jv_string_fmt("Cannot update field at %s index of %s",
                                               jv_kind_name(jv_get_kind(k)),
                                               jv_kind_name(jv_get_kind(t))));
    jv_free(t);
    jv_free(k);
    jv_free(v);
    t = err;
  }
  return t;
}

jv jv_has(jv t, jv k) {
  assert(jv_is_valid(t));
  assert(jv_is_valid(k));
  jv ret;
  if (jv_get_kind(t) == JV_KIND_NULL) {
    jv_free(t);
    jv_free(k);
    ret = jv_false();
  } else if (jv_get_kind(t) == JV_KIND_OBJECT &&
             jv_get_kind(k) == JV_KIND_STRING) {
    jv elem = jv_object_get(t, k);
    ret = jv_bool(jv_is_valid(elem));
    jv_free(elem);
  } else if (jv_get_kind(t) == JV_KIND_ARRAY &&
             jv_get_kind(k) == JV_KIND_NUMBER) {
    double nv = jv_number_value(k);
    if (isnan(nv)) {
      jv_free(t);
      ret = jv_false();
    } else {
      if (nv < INT_MIN) nv = INT_MIN;
      if (nv > INT_MAX) nv = INT_MAX;
      jv elem = jv_array_get(t, (int)nv);
      ret = jv_bool(jv_is_valid(elem));
      jv_free(elem);
    }
    jv_free(k);
  } else {
    ret = jv_invalid_with_msg(jv_string_fmt("Cannot check whether %s has a %s key",
                                            jv_kind_name(jv_get_kind(t)),
                                            jv_kind_name(jv_get_kind(k))));
    jv_free(t);
    jv_free(k);
  }
  return ret;
}

// assumes keys is a sorted array
static jv jv_dels(jv t, jv keys) {
  assert(jv_get_kind(keys) == JV_KIND_ARRAY);
  assert(jv_is_valid(t));

  if (jv_get_kind(t) == JV_KIND_NULL || jv_array_length(jv_copy(keys)) == 0) {
    // no change
  } else if (jv_get_kind(t) == JV_KIND_ARRAY) {
    // extract slices, they must be handled differently
    jv neg_keys = jv_array();
    jv nonneg_keys = jv_array();
    jv new_array = jv_array();
    jv starts = jv_array(), ends = jv_array();
    jv_array_foreach(keys, i, key) {
      if (jv_get_kind(key) == JV_KIND_NUMBER) {
        double nv = jv_number_value(key);
        if (isnan(nv) || nv < INT_MIN || nv > INT_MAX) {
          jv_free(key);
        } else if (nv < 0) {
          neg_keys = jv_array_append(neg_keys, key);
        } else {
          nonneg_keys = jv_array_append(nonneg_keys, key);
        }
      } else if (jv_get_kind(key) == JV_KIND_OBJECT) {
        int start, end;
        jv e = parse_slice(jv_copy(t), key, &start, &end);
        if (jv_get_kind(e) == JV_KIND_TRUE) {
          starts = jv_array_append(starts, jv_number(start));
          ends = jv_array_append(ends, jv_number(end));
        } else {
          jv_free(new_array);
          new_array = e;
          goto arr_out;
        }
      } else {
        jv_free(new_array);
        new_array = jv_invalid_with_msg(jv_string_fmt("Cannot delete %s element of array",
                                                      jv_kind_name(jv_get_kind(key))));
        jv_free(key);
        goto arr_out;
      }
    }

    int neg_idx = 0;
    int nonneg_idx = 0;
    int len = jv_array_length(jv_copy(t));
    for (int i = 0; i < len; ++i) {
      int del = 0;
      while (neg_idx < jv_array_length(jv_copy(neg_keys))) {
        int delidx = len + (int)jv_number_get_value_and_consume(jv_array_get(jv_copy(neg_keys), neg_idx));
        if (i == delidx) {
          del = 1;
        }
        if (i < delidx) {
          break;
        }
        neg_idx++;
      }
      while (nonneg_idx < jv_array_length(jv_copy(nonneg_keys))) {
        int delidx = (int)jv_number_get_value_and_consume(jv_array_get(jv_copy(nonneg_keys), nonneg_idx));
        if (i == delidx) {
          del = 1;
        }
        if (i < delidx) {
          break;
        }
        nonneg_idx++;
      }
      for (int sidx=0; !del && sidx<jv_array_length(jv_copy(starts)); sidx++) {
        if ((int)jv_number_get_value_and_consume(jv_array_get(jv_copy(starts), sidx)) <= i &&
            i < (int)jv_number_get_value_and_consume(jv_array_get(jv_copy(ends), sidx))) {
          del = 1;
        }
      }
      if (!del)
        new_array = jv_array_append(new_array, jv_array_get(jv_copy(t), i));
    }
  arr_out:
    jv_free(neg_keys);
    jv_free(nonneg_keys);
    jv_free(starts);
    jv_free(ends);
    jv_free(t);
    t = new_array;
  } else if (jv_get_kind(t) == JV_KIND_OBJECT) {
    jv_array_foreach(keys, i, k) {
      if (jv_get_kind(k) != JV_KIND_STRING) {
        jv_free(t);
        t = jv_invalid_with_msg(jv_string_fmt("Cannot delete %s field of object",
                                              jv_kind_name(jv_get_kind(k))));
        jv_free(k);
        break;
      }
      t = jv_object_delete(t, k);
    }
  } else {
    jv err = jv_invalid_with_msg(jv_string_fmt("Cannot delete fields from %s",
                                               jv_kind_name(jv_get_kind(t))));
    jv_free(t);
    t = err;
  }
  jv_free(keys);
  return t;
}

#ifndef MAX_PATH_DEPTH
#define MAX_PATH_DEPTH (10000)
#endif

jv jv_setpath(jv root, jv path, jv value) {
  if (jv_get_kind(path) != JV_KIND_ARRAY) {
    jv_free(value);
    jv_free(root);
    jv_free(path);
    return jv_invalid_with_msg(jv_string("Path must be specified as an array"));
  }
  if (jv_array_length(jv_copy(path)) > MAX_PATH_DEPTH) {
    jv_free(value);
    jv_free(root);
    jv_free(path);
    return jv_invalid_with_msg(jv_string("Path too deep"));
  }
  if (!jv_is_valid(root)){
    jv_free(value);
    jv_free(path);
    return root;
  }
  if (jv_array_length(jv_copy(path)) == 0) {
    jv_free(path);
    jv_free(root);
    return value;
  }
  jv pathcurr = jv_array_get(jv_copy(path), 0);
  jv pathrest = jv_array_slice(path, 1, jv_array_length(jv_copy(path)));

  /*
   * We need to be careful not to make extra copies since that leads to
   * quadratic behavior (e.g., when growing large data structures in a
   * reduction with `setpath/2`, i.e., with `|=`.
   */
  if (jv_get_kind(pathcurr) == JV_KIND_OBJECT) {
    // Assignment to slice -- dunno yet how to avoid the extra copy
    return jv_set(root, pathcurr,
                  jv_setpath(jv_get(jv_copy(root), jv_copy(pathcurr)), pathrest, value));
  }

  jv subroot = jv_get(jv_copy(root), jv_copy(pathcurr));
  if (!jv_is_valid(subroot)) {
    jv_free(root);
    jv_free(pathcurr);
    jv_free(pathrest);
    jv_free(value);
    return subroot;
  }

  // To avoid the extra copy we drop the reference from `root` by setting that
  // to null first.
  root = jv_set(root, jv_copy(pathcurr), jv_null());
  if (!jv_is_valid(root)) {
    jv_free(subroot);
    jv_free(pathcurr);
    jv_free(pathrest);
    jv_free(value);
    return root;
  }
  return jv_set(root, pathcurr, jv_setpath(subroot, pathrest, value));
}

jv jv_getpath(jv root, jv path) {
  if (jv_get_kind(path) != JV_KIND_ARRAY) {
    jv_free(root);
    jv_free(path);
    return jv_invalid_with_msg(jv_string("Path must be specified as an array"));
  }
  if (jv_array_length(jv_copy(path)) > MAX_PATH_DEPTH) {
    jv_free(root);
    jv_free(path);
    return jv_invalid_with_msg(jv_string("Path too deep"));
  }
  if (!jv_is_valid(root)) {
    jv_free(path);
    return root;
  }
  if (jv_array_length(jv_copy(path)) == 0) {
    jv_free(path);
    return root;
  }
  jv pathcurr = jv_array_get(jv_copy(path), 0);
  jv pathrest = jv_array_slice(path, 1, jv_array_length(jv_copy(path)));
  return jv_getpath(jv_get(root, pathcurr), pathrest);
}

// assumes paths is a sorted array of arrays
static jv delpaths_sorted(jv object, jv paths, int start) {
  jv delkeys = jv_array();
  for (int i=0; i<jv_array_length(jv_copy(paths));) {
    assert(jv_array_length(jv_array_get(jv_copy(paths), i)) > start);
    int delkey = jv_array_length(jv_array_get(jv_copy(paths), i)) == start + 1;
    jv key = jv_array_get(jv_array_get(jv_copy(paths), i), start);
    int j = i;
    do
      j++;
    while (j < jv_array_length(jv_copy(paths)) &&
           jv_equal(jv_copy(key), jv_array_get(jv_array_get(jv_copy(paths), j), start)) == 1);
    // if i <= entry < j, then entry starts with key
    if (delkey) {
      // deleting this entire key, we don't care about any more specific deletions
      delkeys = jv_array_append(delkeys, key);
    } else {
      // deleting certain sub-parts of this key
      jv subobject = jv_get(jv_copy(object), jv_copy(key));
      if (!jv_is_valid(subobject)) {
        jv_free(key);
        jv_free(object);
        object = subobject;
        break;
      } else if (jv_get_kind(subobject) == JV_KIND_NULL) {
        jv_free(key);
        jv_free(subobject);
      } else {
        jv newsubobject = delpaths_sorted(subobject, jv_array_slice(jv_copy(paths), i, j), start+1);
        if (!jv_is_valid(newsubobject)) {
          jv_free(key);
          jv_free(object);
          object = newsubobject;
          break;
        }
        object = jv_set(object, key, newsubobject);
      }
      if (!jv_is_valid(object)) break;
    }
    i = j;
  }
  jv_free(paths);
  if (jv_is_valid(object))
    object = jv_dels(object, delkeys);
  else
    jv_free(delkeys);
  return object;
}

jv jv_delpaths(jv object, jv paths) {
  if (jv_get_kind(paths) != JV_KIND_ARRAY) {
    jv_free(object);
    jv_free(paths);
    return jv_invalid_with_msg(jv_string("Paths must be specified as an array"));
  }
  paths = jv_sort(paths, jv_copy(paths));
  jv_array_foreach(paths, i, elem) {
    if (jv_get_kind(elem) != JV_KIND_ARRAY) {
      jv_free(object);
      jv_free(paths);
      jv err = jv_invalid_with_msg(jv_string_fmt("Path must be specified as array, not %s",
                                                 jv_kind_name(jv_get_kind(elem))));
      jv_free(elem);
      return err;
    }
    if (jv_array_length(jv_copy(elem)) > MAX_PATH_DEPTH) {
      jv_free(object);
      jv_free(paths);
      jv_free(elem);
      return jv_invalid_with_msg(jv_string("Path too deep"));
    }
    jv_free(elem);
  }
  if (jv_array_length(jv_copy(paths)) == 0) {
    // nothing is being deleted
    jv_free(paths);
    return object;
  }
  if (jv_array_length(jv_array_get(jv_copy(paths), 0)) == 0) {
    // everything is being deleted
    jv_free(paths);
    jv_free(object);
    return jv_null();
  }
  return delpaths_sorted(object, paths, 0);
}


static int string_cmp(const void* pa, const void* pb){
  const jv* a = pa;
  const jv* b = pb;
  int lena = jv_string_length_bytes(jv_copy(*a));
  int lenb = jv_string_length_bytes(jv_copy(*b));
  int minlen = lena < lenb ? lena : lenb;
  int r = memcmp(jv_string_value(*a), jv_string_value(*b), minlen);
  if (r == 0) r = lena - lenb;
  return r;
}

jv jv_keys_unsorted(jv x) {
  if (jv_get_kind(x) != JV_KIND_OBJECT)
    return jv_keys(x);
  jv answer = jv_array_sized(jv_object_length(jv_copy(x)));
  jv_object_foreach(x, key, value) {
    answer = jv_array_append(answer, key);
    jv_free(value);
  }
  jv_free(x);
  return answer;
}

jv jv_keys(jv x) {
  if (jv_get_kind(x) == JV_KIND_OBJECT) {
    int nkeys = jv_object_length(jv_copy(x));
    if (nkeys == 0) {
      jv_free(x);
      return jv_array();
    }
    jv* keys = jv_mem_calloc(nkeys, sizeof(jv));
    int kidx = 0;
    jv_object_foreach(x, key, value) {
      keys[kidx++] = key;
      jv_free(value);
    }
    qsort(keys, nkeys, sizeof(jv), string_cmp);
    jv answer = jv_array_sized(nkeys);
    for (int i = 0; i<nkeys; i++) {
      answer = jv_array_append(answer, keys[i]);
    }
    jv_mem_free(keys);
    jv_free(x);
    return answer;
  } else if (jv_get_kind(x) == JV_KIND_ARRAY) {
    int n = jv_array_length(x);
    jv answer = jv_array();
    for (int i=0; i<n; i++){
      answer = jv_array_set(answer, i, jv_number(i));
    }
    return answer;
  } else {
    assert(0 && "jv_keys passed something neither object nor array");
    return jv_invalid();
  }
}

static int jvp_cmp(jv a, jv b, int depth) {
  if (depth > MAX_CMP_DEPTH) {
    jv_free(a);
    jv_free(b);
    return INT_MIN;
  }

  if (jv_get_kind(a) != jv_get_kind(b)) {
    int r = (int)jv_get_kind(a) - (int)jv_get_kind(b);
    jv_free(a);
    jv_free(b);
    return r;
  }
  int r = 0;
  switch (jv_get_kind(a)) {
  default:
    assert(0 && "invalid kind passed to jv_cmp");
  case JV_KIND_NULL:
  case JV_KIND_FALSE:
  case JV_KIND_TRUE:
    // there's only one of each of these values
    break;

  case JV_KIND_NUMBER: {
    if (jvp_number_is_nan(a)) {
      r = jvp_cmp(jv_null(), jv_copy(b), depth);
    } else if (jvp_number_is_nan(b)) {
      r = jvp_cmp(jv_copy(a), jv_null(), depth);
    } else {
      r = jvp_number_cmp(a, b);
    }
    break;
  }

  case JV_KIND_STRING: {
    r = string_cmp(&a, &b);
    break;
  }

  case JV_KIND_ARRAY: {
    // Lexical ordering of arrays
    int i = 0;
    while (r == 0) {
      int a_done = i >= jv_array_length(jv_copy(a));
      int b_done = i >= jv_array_length(jv_copy(b));
      if (a_done || b_done) {
        r = b_done - a_done; //suddenly, logic
        break;
      }
      jv xa = jv_array_get(jv_copy(a), i);
      jv xb = jv_array_get(jv_copy(b), i);
      r = jvp_cmp(xa, xb, depth + 1);
      if (r == INT_MIN)
        break;
      i++;
    }
    break;
  }

  case JV_KIND_OBJECT: {
    jv keys_a = jv_keys(jv_copy(a));
    jv keys_b = jv_keys(jv_copy(b));
    r = jvp_cmp(jv_copy(keys_a), keys_b, depth + 1);
    if (r == 0) {
      jv_array_foreach(keys_a, i, key) {
        jv xa = jv_object_get(jv_copy(a), jv_copy(key));
        jv xb = jv_object_get(jv_copy(b), key);
        r = jvp_cmp(xa, xb, depth + 1);
        if (r != 0)
          break;
      }
    }
    jv_free(keys_a);
    break;
  }
  }

  jv_free(a);
  jv_free(b);
  return r;
}

// Returns <0, 0, >0 if a is less than, equal to, or greater than b, or
// INT_MIN if the comparison is too deep
int jv_cmp(jv a, jv b) {
  return jvp_cmp(a, b, 0);
}

struct sort_entry {
  jv object;
  jv key;
  int index;
  /* Compact order-preserving key computed once per entry by tok_encode.
     NULL when the entry is sorted with the generic jv_cmp comparator. */
  unsigned char *tok;
  int toklen;
};

static void sort_entry_array_free(struct sort_entry* entries, int start, int n) {
  for (int i = start; i < n; i++) {
    jv_free(entries[i].key);
    jv_free(entries[i].object);
    jv_mem_free(entries[i].tok);
  }
  jv_mem_free(entries);
}

static int sort_cmp(const void* pa, const void* pb) {
  const struct sort_entry* a = pa;
  const struct sort_entry* b = pb;
  int r = jv_cmp(jv_copy(a->key), jv_copy(b->key));
  if (r == INT_MIN) {
    sort_cmp_state.too_deep = 1;
    return 0;
  }
  // comparing by index if r == 0 makes the sort stable
  return r ? r : (a->index - b->index);
}

/*
 * Fast ordering path.
 *
 * The generic comparator jvp_cmp is exact but expensive: every comparison
 * copies jv values and, for objects, rebuilds and sorts the key list.  For
 * the common case where every key is a finite, non-NaN value whose numbers
 * share one representation class (parsed decimal literals or native
 * doubles), each key is encoded once into a compact byte token whose
 * lexicographic order is identical to jv_cmp order.  Sorting then compares
 * tokens with memcmp and token equality is identical to jv_equal.
 *
 * Anything outside that domain (NaN, nesting past MAX_CMP_DEPTH, a mix of
 * literal and native numbers) discards the tokens and uses the original
 * qsort + jv_cmp implementation below, so observable results, stderr and
 * exit codes are unchanged.
 */

#define TOK_NUM_LITERAL 1
#define TOK_NUM_NATIVE  2

struct tokbuf {
  unsigned char *data;
  int len;
  int cap;
};

static void tokbuf_init(struct tokbuf *b) { b->data = NULL; b->len = b->cap = 0; }

static void tokbuf_reserve(struct tokbuf *b, int extra) {
  if (b->len + extra <= b->cap) return;
  int cap = b->cap ? b->cap : 64;
  while (cap < b->len + extra) cap <<= 1;
  b->data = jv_mem_realloc(b->data, (size_t)cap);
  b->cap = cap;
}

static void tokbuf_byte(struct tokbuf *b, unsigned char c) {
  tokbuf_reserve(b, 1);
  b->data[b->len++] = c;
}

static void tokbuf_put(struct tokbuf *b, const void *p, int n) {
  if (n <= 0) return;
  tokbuf_reserve(b, n);
  memcpy(b->data + b->len, p, (size_t)n);
  b->len += n;
}

/* Order-preserving escaping for byte strings: 0x00 and 0x01 are escaped
 * with lead byte 0x01, so encoded content never contains 0x00.  The caller
 * appends a 0x00 terminator which sorts below every encoded content byte,
 * giving the usual shorter-prefix-is-smaller rule. */
static void tok_string_encode(struct tokbuf *tb, const char *s, int len) {
  for (int i = 0; i < len; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c == 0x00) tokbuf_put(tb, "\x01\x01", 2);
    else if (c == 0x01) tokbuf_put(tb, "\x01\x02", 2);
    else tokbuf_byte(tb, c);
  }
  tokbuf_byte(tb, 0x00);
}

static void tok_emit_be64(struct tokbuf *tb, uint64_t v) {
  unsigned char be[8];
  for (int i = 7; i >= 0; i--) { be[i] = (unsigned char)(v & 0xff); v >>= 8; }
  tokbuf_put(tb, be, 8);
}

/* Order-preserving key for a native double; NaN is handled by the caller.
 * -0 is canonicalized to +0 so the two writings compare equal. */
static void tok_number_native(struct tokbuf *tb, double d) {
  uint64_t bits;
  memcpy(&bits, &d, sizeof(bits));
  if (d == 0.0) bits = 0;
  if (bits & 0x8000000000000000ULL) bits = ~bits;
  else bits |= 0x8000000000000000ULL;
  tok_emit_be64(tb, bits);
}

#ifdef USE_DECNUM
/* Emit the canonical exact-decimal key for a parsed literal number.  The
 * encoding is built directly from the decNumber digits in jv.c; use a stack
 * buffer for the common case and heap only for extremely long literals. */
static void tok_number_literal(struct tokbuf *tb, jv n) {
  unsigned char nk[160];
  int kl = jvp_literal_number_sort_key(n, nk, (int)sizeof(nk));
  if (kl < 0) { tokbuf_byte(tb, 0x02); return; } /* NaN/Inf: caller falls back */
  if (kl <= (int)sizeof(nk)) {
    tokbuf_put(tb, nk, kl);
  } else {
    unsigned char *big = jv_mem_alloc((size_t)kl);
    int kl2 = jvp_literal_number_sort_key(n, big, kl);
    tokbuf_put(tb, big, kl2 > 0 ? kl2 : kl);
    jv_mem_free(big);
  }
}
#endif /* USE_DECNUM */

#define TOK_ENCODE_OK 0
#define TOK_ENCODE_DEEP 1

struct tok_kv {
  const jv *key;
  const jv *val;
  int klen;
};

static int tok_kv_cmp(const void *pa, const void *pb) {
  const struct tok_kv *a = pa, *b = pb;
  int m = a->klen < b->klen ? a->klen : b->klen;
  int r = memcmp(jv_string_value(*a->key), jv_string_value(*b->key), (size_t)m);
  if (r != 0) return r < 0 ? -1 : 1;
  return a->klen - b->klen;
}

/* Encode the borrowed jv *v into tb.  The first byte is always the jv kind
 * rank, matching the kind-ordering branch of jvp_cmp.  Returns
 * TOK_ENCODE_DEEP once the comparison depth limit is exceeded. */
static int tok_encode(const jv *v, struct tokbuf *tb, int depth,
                      int *nummask, int *has_nan) {
  if (depth > MAX_CMP_DEPTH) return TOK_ENCODE_DEEP;
  jv_kind kind = jv_get_kind(*v);
  tokbuf_byte(tb, (unsigned char)kind);
  switch (kind) {
  case JV_KIND_INVALID:
    break;
  case JV_KIND_NULL:
  case JV_KIND_FALSE:
  case JV_KIND_TRUE:
    break;
  case JV_KIND_NUMBER:
    if (jvp_number_is_nan(*v)) {
      *has_nan = 1;
      tok_number_native(tb, 0.0);
      break;
    }
#ifdef USE_DECNUM
    if (jv_number_has_literal(*v)) {
      *nummask |= TOK_NUM_LITERAL;
      tok_number_literal(tb, *v);
      break;
    }
#endif
    *nummask |= TOK_NUM_NATIVE;
    tok_number_native(tb, jv_number_value(*v));
    break;
  case JV_KIND_STRING: {
    int len = jvp_string_length_borrowed(*v);
    tok_string_encode(tb, jv_string_value(*v), len);
    break;
  }
  case JV_KIND_ARRAY: {
    int n = jvp_array_len_borrowed(*v);
    for (int i = 0; i < n; i++) {
      const jv *elem = jvp_array_slot_borrowed(*v, i);
      if (!elem) return TOK_ENCODE_DEEP;
      int rc = tok_encode(elem, tb, depth + 1, nummask, has_nan);
      if (rc != TOK_ENCODE_OK) return rc;
    }
    tokbuf_byte(tb, 0x00); /* array end */
    break;
  }
  case JV_KIND_OBJECT: {
    int cap = jvp_object_capacity_borrowed(*v);
    int cnt = 0;
    for (int i = 0; i < cap; i++)
      if (jvp_object_slot_used_borrowed(*v, i)) cnt++;
    /* Heap allocation (not an inline stack array) so recursive frames stay
     * small for the repository's ~10000-deep nesting tests. */
    struct tok_kv *kvs = jv_mem_alloc((size_t)(cnt ? cnt : 1) * sizeof(*kvs));
    int w = 0;
    for (int i = 0; i < cap; i++) {
      if (!jvp_object_slot_used_borrowed(*v, i)) continue;
      const jv *k = jvp_object_key_borrowed(*v, i);
      kvs[w].key = k;
      kvs[w].val = jvp_object_value_borrowed(*v, i);
      kvs[w].klen = jvp_string_length_borrowed(*k);
      w++;
    }
    /* jvp_cmp compares the sorted key list first; sort with the same
     * byte-wise order as string_cmp / jv_keys.  Small key sets use an
     * insertion sort to avoid a qsort call per object. */
    if (cnt > 1 && cnt <= 32) {
      for (int i = 1; i < cnt; i++) {
        struct tok_kv x = kvs[i];
        int j = i;
        while (j > 0 && tok_kv_cmp(&x, &kvs[j - 1]) < 0) {
          kvs[j] = kvs[j - 1];
          j--;
        }
        kvs[j] = x;
      }
    } else if (cnt > 1) {
      qsort(kvs, (size_t)cnt, sizeof(*kvs), tok_kv_cmp);
    }
    /* synthetic sorted-key array (depth+1 in jvp_cmp) */
    tokbuf_byte(tb, (unsigned char)JV_KIND_ARRAY);
    for (int i = 0; i < cnt; i++) {
      int rc = tok_encode(kvs[i].key, tb, depth + 2, nummask, has_nan);
      if (rc != TOK_ENCODE_OK) {
        jv_mem_free(kvs);
        return rc;
      }
    }
    tokbuf_byte(tb, 0x00); /* key array end */
    /* values in sorted-key order (depth+1 in jvp_cmp) */
    for (int i = 0; i < cnt; i++) {
      int rc = tok_encode(kvs[i].val, tb, depth + 1, nummask, has_nan);
      if (rc != TOK_ENCODE_OK) {
        jv_mem_free(kvs);
        return rc;
      }
    }
    jv_mem_free(kvs);
    tokbuf_byte(tb, 0x00); /* object end */
    break;
  }
  }
  return TOK_ENCODE_OK;
}

static int token_cmp(const unsigned char *a, int la,
                     const unsigned char *b, int lb) {
  int m = la < lb ? la : lb;
  int r = memcmp(a, b, (size_t)m);
  if (r != 0) return r < 0 ? -1 : 1;
  if (la == lb) return 0;
  return la < lb ? -1 : 1;
}

/* Direct, inlinable comparator for the (token, original-index) total order.
 * Indices are unique, so this never returns 0 for two distinct entries. */
static inline int token_entry_cmp(const struct sort_entry *a,
                                  const struct sort_entry *b) {
  int r = token_cmp(a->tok, a->toklen, b->tok, b->toklen);
  if (r != 0) return r;
  return a->index < b->index ? -1 : (a->index > b->index ? 1 : 0);
}

static inline void token_entry_swap(struct sort_entry *a, int i, int j) {
  struct sort_entry t = a[i];
  a[i] = a[j];
  a[j] = t;
}

static void token_insertion_sort(struct sort_entry *a, int lo, int hi) {
  for (int i = lo + 1; i < hi; i++) {
    struct sort_entry x = a[i];
    int j = i;
    while (j > lo && token_entry_cmp(&x, &a[j - 1]) < 0) {
      a[j] = a[j - 1];
      j--;
    }
    a[j] = x;
  }
}

static void token_heap_sift(struct sort_entry *a, int root, int n) {
  struct sort_entry x = a[root];
  while (1) {
    int child = 2 * root + 1;
    if (child >= n) break;
    if (child + 1 < n && token_entry_cmp(&a[child + 1], &a[child]) > 0)
      child++;
    if (token_entry_cmp(&x, &a[child]) >= 0) break;
    a[root] = a[child];
    root = child;
  }
  a[root] = x;
}

static void token_heapsort(struct sort_entry *a, int n) {
  for (int i = n / 2 - 1; i >= 0; i--) token_heap_sift(a, i, n);
  for (int i = n - 1; i > 0; i--) {
    token_entry_swap(a, 0, i);
    token_heap_sift(a, 0, i);
  }
}

/* Introsort with median-of-three pivots and a heapsort fallback once the
 * recursion budget is exhausted, giving O(n log n) worst case. */
static void token_introsort(struct sort_entry *a, int lo, int hi, int depth) {
  int n = hi - lo;
  if (n <= 16) {
    token_insertion_sort(a, lo, hi);
    return;
  }
  if (depth == 0) {
    token_heapsort(a + lo, n);
    return;
  }
  int mid = lo + n / 2;
  if (token_entry_cmp(&a[lo], &a[mid]) > 0) token_entry_swap(a, lo, mid);
  if (token_entry_cmp(&a[lo], &a[hi - 1]) > 0) token_entry_swap(a, lo, hi - 1);
  if (token_entry_cmp(&a[mid], &a[hi - 1]) > 0) token_entry_swap(a, mid, hi - 1);
  struct sort_entry pivot = a[hi - 1];
  int i = lo;
  for (int j = lo; j < hi - 1; j++) {
    if (token_entry_cmp(&a[j], &pivot) < 0) {
      token_entry_swap(a, i, j);
      i++;
    }
  }
  token_entry_swap(a, i, hi - 1);
  token_introsort(a, lo, i, depth - 1);
  token_introsort(a, i + 1, hi, depth - 1);
}

static void token_sort_entries(struct sort_entry *entries, int n) {
  if (n <= 1) return;
  int depth = 0;
  for (int d = n; d > 0; d >>= 1) depth++;
  token_introsort(entries, 0, n, depth * 2 + 1);
}

static int tokens_equal(const struct sort_entry *a, const struct sort_entry *b) {
  return a->toklen == b->toklen &&
         memcmp(a->tok, b->tok, (size_t)a->toklen) == 0;
}

/* Extract owned object/key pairs for every index; consumes objects/keys.
 * Returns NULL for n == 0 (and frees both arrays in that case). */
static struct sort_entry *sort_entries_build(jv objects, jv keys, int *out_n) {
  int n = jv_array_length(jv_copy(objects));
  assert(n == jv_array_length(jv_copy(keys)));
  *out_n = n;
  if (n == 0) {
    jv_free(objects);
    jv_free(keys);
    return NULL;
  }
  struct sort_entry *entries = jv_mem_calloc((size_t)n, sizeof(*entries));
  for (int i = 0; i < n; i++) {
    entries[i].object = jv_array_get(jv_copy(objects), i);
    entries[i].key = jv_array_get(jv_copy(keys), i);
    entries[i].index = i;
  }
  jv_free(objects);
  jv_free(keys);
  return entries;
}

/* Build tokens for every entry.  Returns 1 when token order can replace
 * jv_cmp/jv_equal for the whole array; otherwise the tokens are discarded
 * and the caller uses the legacy comparator path. */
static int sort_entries_tokenize(struct sort_entry *entries, int n) {
  int global_mask = 0;
  int any_nan = 0;
  int deep = 0;
  for (int i = 0; i < n; i++) {
    struct tokbuf tb;
    tokbuf_init(&tb);
    int mask = 0, nan = 0;
    if (tok_encode(&entries[i].key, &tb, 0, &mask, &nan) != TOK_ENCODE_OK)
      deep = 1;
    if (nan) any_nan = 1;
    global_mask |= mask;
    if (tb.len > 0) {
      entries[i].tok = tb.data;
      entries[i].toklen = tb.len;
    } else {
      jv_mem_free(tb.data);
    }
  }
  int fast = !deep && !any_nan &&
             global_mask != (TOK_NUM_LITERAL | TOK_NUM_NATIVE);
  if (!fast) {
    for (int i = 0; i < n; i++) {
      jv_mem_free(entries[i].tok);
      entries[i].tok = NULL;
      entries[i].toklen = 0;
    }
  }
  return fast;
}

static void entries_legacy_qsort(struct sort_entry *entries, int n) {
  sort_cmp_state.too_deep = 0;
  qsort(entries, (size_t)n, sizeof(*entries), sort_cmp);
}

static jv sort_result_legacy(struct sort_entry *entries, int n) {
  jv ret = jv_array();
  for (int i = 0; i < n; i++) {
    jv_free(entries[i].key);
    ret = jv_array_set(ret, i, entries[i].object);
  }
  jv_mem_free(entries);
  return ret;
}

static jv group_result_legacy(struct sort_entry *entries, int n) {
  jv ret = jv_array();
  if (n > 0) {
    jv curr_key = entries[0].key;
    jv group = jv_array_append(jv_array(), entries[0].object);
    for (int i = 1; i < n; i++) {
      int equal = jv_equal(jv_copy(curr_key), jv_copy(entries[i].key));
      if (equal < 0) {
        jv_free(curr_key);
        jv_free(group);
        sort_entry_array_free(entries, i, n);
        jv_free(ret);
        return jv_invalid_with_msg(jv_string("Equality check too deep"));
      }
      if (equal) {
        jv_free(entries[i].key);
      } else {
        jv_free(curr_key);
        curr_key = entries[i].key;
        ret = jv_array_append(ret, group);
        group = jv_array();
      }
      group = jv_array_append(group, entries[i].object);
    }
    jv_free(curr_key);
    ret = jv_array_append(ret, group);
  }
  jv_mem_free(entries);
  return ret;
}

static jv unique_result_legacy(struct sort_entry *entries, int n) {
  jv ret = jv_array();
  jv curr_key = jv_invalid();
  for (int i = 0; i < n; i++) {
    int equal = jv_equal(jv_copy(curr_key), jv_copy(entries[i].key));
    if (equal < 0) {
      jv_free(curr_key);
      sort_entry_array_free(entries, i, n);
      jv_free(ret);
      return jv_invalid_with_msg(jv_string("Equality check too deep"));
    }
    if (equal) {
      jv_free(entries[i].key);
      jv_free(entries[i].object);
    } else {
      jv_free(curr_key);
      curr_key = entries[i].key;
      ret = jv_array_append(ret, entries[i].object);
    }
  }
  jv_free(curr_key);
  jv_mem_free(entries);
  return ret;
}

/* Fast group_by: token-equal keys form contiguous runs after the token sort. */
static jv group_result_fast(struct sort_entry *entries, int n) {
  jv ret = jv_array();
  int start = 0;
  while (start < n) {
    int end = start + 1;
    while (end < n && tokens_equal(&entries[start], &entries[end])) end++;
    int runlen = end - start;
    jv group = jv_array_sized(runlen);
    for (int i = 0; i < runlen; i++)
      group = jv_array_set(group, i, entries[start + i].object);
    ret = jv_array_append(ret, group);
    for (int i = start; i < end; i++) {
      jv_free(entries[i].key);
      jv_mem_free(entries[i].tok);
    }
    start = end;
  }
  jv_mem_free(entries);
  return ret;
}

/* Fast unique: keep the first (index-ordered) object of each token run. */
static jv unique_result_fast(struct sort_entry *entries, int n) {
  int nruns = 0;
  for (int i = 0; i < n; ) {
    int j = i + 1;
    while (j < n && tokens_equal(&entries[i], &entries[j])) j++;
    nruns++;
    i = j;
  }
  jv ret = jv_array_sized(nruns);
  int out = 0;
  int start = 0;
  while (start < n) {
    int end = start + 1;
    while (end < n && tokens_equal(&entries[start], &entries[end])) end++;
    ret = jv_array_set(ret, out++, entries[start].object);
    jv_free(entries[start].key);
    jv_mem_free(entries[start].tok);
    for (int i = start + 1; i < end; i++) {
      jv_free(entries[i].key);
      jv_free(entries[i].object);
      jv_mem_free(entries[i].tok);
    }
    start = end;
  }
  jv_mem_free(entries);
  return ret;
}

jv jv_sort(jv objects, jv keys) {
  assert(jv_get_kind(objects) == JV_KIND_ARRAY);
  assert(jv_get_kind(keys) == JV_KIND_ARRAY);
  int n;
  struct sort_entry *entries = sort_entries_build(objects, keys, &n);
  if (n == 0) return jv_array();
  if (sort_entries_tokenize(entries, n)) {
    token_sort_entries(entries, n);
    jv ret = jv_array_sized(n);
    for (int i = 0; i < n; i++) {
      ret = jv_array_set(ret, i, entries[i].object);
      jv_free(entries[i].key);
      jv_mem_free(entries[i].tok);
    }
    jv_mem_free(entries);
    return ret;
  }
  entries_legacy_qsort(entries, n);
  if (sort_cmp_state.too_deep) {
    sort_entry_array_free(entries, 0, n);
    return jv_invalid_with_msg(jv_string("Comparison too deep"));
  }
  return sort_result_legacy(entries, n);
}

jv jv_group(jv objects, jv keys) {
  assert(jv_get_kind(objects) == JV_KIND_ARRAY);
  assert(jv_get_kind(keys) == JV_KIND_ARRAY);
  int n;
  struct sort_entry *entries = sort_entries_build(objects, keys, &n);
  if (n == 0) return jv_array();
  if (sort_entries_tokenize(entries, n)) {
    token_sort_entries(entries, n);
    return group_result_fast(entries, n);
  }
  entries_legacy_qsort(entries, n);
  if (sort_cmp_state.too_deep) {
    sort_entry_array_free(entries, 0, n);
    return jv_invalid_with_msg(jv_string("Comparison too deep"));
  }
  return group_result_legacy(entries, n);
}

jv jv_unique(jv objects, jv keys) {
  assert(jv_get_kind(objects) == JV_KIND_ARRAY);
  assert(jv_get_kind(keys) == JV_KIND_ARRAY);
  int n;
  struct sort_entry *entries = sort_entries_build(objects, keys, &n);
  if (n == 0) return jv_array();
  if (sort_entries_tokenize(entries, n)) {
    token_sort_entries(entries, n);
    return unique_result_fast(entries, n);
  }
  entries_legacy_qsort(entries, n);
  if (sort_cmp_state.too_deep) {
    sort_entry_array_free(entries, 0, n);
    return jv_invalid_with_msg(jv_string("Comparison too deep"));
  }
  return unique_result_legacy(entries, n);
}

/* Extremum scan used by min/max and min_by/max_by.  Validates nothing (the
 * callers check kinds and lengths) and consumes both arrays.  The token path
 * applies the exact tie rules of the original linear scan: min keeps the
 * first strict minimum, max replaces on >= so the last maximum wins. */
jv jvp_minmax_by(jv values, jv keys, int is_min) {
  int n;
  struct sort_entry *entries = sort_entries_build(values, keys, &n);
  if (n == 0) return jv_null();
  if (sort_entries_tokenize(entries, n)) {
    int best = 0;
    for (int i = 1; i < n; i++) {
      int cmp = token_cmp(entries[i].tok, entries[i].toklen,
                          entries[best].tok, entries[best].toklen);
      if ((cmp < 0) == (is_min == 1)) best = i;
    }
    jv ret = entries[best].object;
    for (int i = 0; i < n; i++) {
      if (i != best) jv_free(entries[i].object);
      jv_free(entries[i].key);
      jv_mem_free(entries[i].tok);
    }
    jv_mem_free(entries);
    return ret;
  }
  int best = 0;
  for (int i = 1; i < n; i++) {
    int cmp = jv_cmp(jv_copy(entries[i].key), jv_copy(entries[best].key));
    if (cmp == INT_MIN) {
      sort_entry_array_free(entries, 0, n);
      return jv_invalid_with_msg(jv_string("Comparison too deep"));
    }
    if ((cmp < 0) == (is_min == 1)) best = i;
  }
  jv ret = entries[best].object;
  for (int i = 0; i < n; i++) {
    if (i != best) jv_free(entries[i].object);
    jv_free(entries[i].key);
    jv_mem_free(entries[i].tok);
  }
  jv_mem_free(entries);
  return ret;
}
