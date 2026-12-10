//  Copyright 2013 Google Inc. All Rights Reserved.
//
//  Licensed under the Apache License, Version 2.0 (the "License");
//  you may not use this file except in compliance with the License.
//  You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
//  Unless required by applicable law or agreed to in writing, software
//  distributed under the License is distributed on an "AS IS" BASIS,
//  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
//  See the License for the specific language governing permissions and
//  limitations under the License.

#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#include <time.h>
#include <windows.h>
#else
#include <pthread.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define MAX_STRING 100
#define EXP_TABLE_SIZE 1000
#define MAX_EXP 6
#define MAX_SENTENCE_LENGTH 1000
#define MAX_CODE_LENGTH 40

// Original release hard-wired a 30 million-slot vocabulary hash table and a
// 100 million-entry unigram table.  For the multi-MB corpora used here those
// two arrays dominated peak RSS (~120 MiB and ~400 MiB) while holding only a
// few thousand live entries.  Both are now sized to the actual vocabulary.
#define VOCAB_HASH_INIT  (1 << 14)   // initial open-addressing hash slots
#define VOCAB_HASH_MAX   (1 << 28)   // cap so a pathological file cannot run away
#define UNIGRAM_TABLE_SIZE 100000000LL  // logical resolution of the original table
// Hint buckets have a power-of-two width so a lookup computes the bucket index
// with a shift instead of a divide.  The binary-search fallback keeps the
// result exact regardless of whether the width divides the table size.
#define UNIGRAM_HINT_SHIFT 11
#define UNIGRAM_HINT_WIDTH (1LL << UNIGRAM_HINT_SHIFT)
#define UNIGRAM_HINT_SIZE  (UNIGRAM_TABLE_SIZE / UNIGRAM_HINT_WIDTH + 1)
#define IO_BUF_SIZE (1 << 16)

typedef float real;                    // Precision of float numbers

struct vocab_word {
  long long cn;
  int *point;
  char *word, *code, codelen;
};

char train_file[MAX_STRING], output_file[MAX_STRING];
char save_vocab_file[MAX_STRING], read_vocab_file[MAX_STRING];
struct vocab_word *vocab;
int binary = 0, cbow = 1, debug_mode = 2, window = 5, min_count = 5, num_threads = 12, min_reduce = 1;
int *vocab_hash;
int vocab_hash_size = VOCAB_HASH_INIT;
long long vocab_max_size = 1000, vocab_size = 0, layer1_size = 100;
long long train_words = 0, word_count_actual = 0, iter = 5, file_size = 0, classes = 0;
real alpha = 0.025, starting_alpha, sample = 1e-3;
real *syn0, *syn1, *syn1neg, *expTable;
clock_t start;

int hs = 0, negative = 5;

// Compact replacement for the original 1e8-int unigram table.
// unigram_boundary[j] is the first slot of the logical 1e8 table occupied by
// word j; unigram_hint[] is a direct-mapped accelerator for the binary search.
long long *unigram_boundary;
int *unigram_hint;

// Pre-tokenized training stream: one vocabulary index per token, 0 == </s>.
int *train_stream;
long long train_stream_size;

// Per-word subsampling threshold.  The original recomputes the same
// sqrt/divide expression for every token on every epoch even though it depends
// only on the word's count, so it is precomputed once into identical float bits.
real *sample_table;

// Bump-arena for vocabulary strings.  Dirty corpora contain hundreds of
// thousands of one-off long tokens; allocating each with its own malloc wastes
// heap headers and leaves freed pages resident (driving peak RSS).  Strings are
// sub-allocated from fixed blocks that are never moved, so every stored pointer
// stays valid until the whole arena is released after vocabulary pruning.
struct str_block {
  struct str_block *next;
  size_t cap, used;
  char data[];
};
static struct str_block *arena_head, *arena_cur;

static char *ArenaAlloc(size_t n) {
  if (arena_cur == NULL || arena_cur->used + n > arena_cur->cap) {
    size_t cap = (size_t)1 << 20;
    if (n > cap) cap = n;
    struct str_block *b = (struct str_block *)malloc(sizeof(struct str_block) + cap);
    if (b == NULL) { printf("Memory allocation failed\n"); exit(1); }
    b->next = NULL; b->cap = cap; b->used = 0;
    if (arena_cur != NULL) arena_cur->next = b; else arena_head = b;
    arena_cur = b;
  }
  char *p = arena_cur->data + arena_cur->used;
  arena_cur->used += n;
  return p;
}

static void ArenaFreeAll(void) {
  struct str_block *b = arena_head;
  while (b != NULL) { struct str_block *next = b->next; free(b); b = next; }
  arena_head = arena_cur = NULL;
}

// Buffered file reader matching the byte-at-a-time semantics of the original.
struct reader {
  FILE *fin;
  char buf[IO_BUF_SIZE];
  long long pos, len;
  int eof;
};

static void reader_init(struct reader *r, FILE *fin) {
  r->fin = fin;
  r->pos = r->len = 0;
  r->eof = 0;
}

// Returns the next byte, or -1 at end of file.
static inline int reader_getc(struct reader *r) {
  if (r->pos >= r->len) {
    if (r->eof) return -1;
    size_t got = fread(r->buf, 1, IO_BUF_SIZE, r->fin);
    r->len = (long long)got;
    r->pos = 0;
    if (got == 0) { r->eof = 1; return -1; }
  }
  return (unsigned char)r->buf[r->pos++];
}

// Grow the open-addressing hash table and rehash every live vocabulary entry.
static void GrowVocabHash(int new_size) {
  int *old = vocab_hash;
  int *nh = (int *)malloc((size_t)new_size * sizeof(int));
  if (nh == NULL) { printf("Memory allocation failed\n"); exit(1); }
  for (int k = 0; k < new_size; k++) nh[k] = -1;
  for (long long v = 0; v < vocab_size; v++) {
    // Must match GetWordHash exactly, including signed-char byte handling,
    // otherwise words containing bytes >= 0x80 land in the wrong slot.
    unsigned long long h = 0;
    for (int k = 0; vocab[v].word[k]; k++) h = h * 257 + vocab[v].word[k];
    unsigned int hash = (unsigned int)(h % new_size);
    while (nh[hash] != -1) hash = (hash + 1) % new_size;
    nh[hash] = (int)v;
  }
  free(old);
  vocab_hash = nh;
  vocab_hash_size = new_size;
}

// Reads a single word, assuming space + tab + EOL to be word boundaries.
// Bit-for-bit compatible with the original fgetc-based ReadWord, including
// carriage-return skipping, the 99-character truncation overwrite rule and the
// synthetic </s> token emitted for every newline byte.
void ReadWord(char *word, FILE *fin) {
  int a = 0, ch;
  while (!feof(fin)) {
    ch = fgetc(fin);
    if (ch == 13) continue;
    if ((ch == ' ') || (ch == '\t') || (ch == '\n')) {
      if (a > 0) {
        if (ch == '\n') ungetc(ch, fin);
        break;
      }
      if (ch == '\n') {
        strcpy(word, (char *)"</s>");
        return;
      } else continue;
    }
    word[a] = (char)ch;
    a++;
    if (a >= MAX_STRING - 1) a--;   // Truncate too long words
  }
  word[a] = 0;
}

// Buffered twin of ReadWord over a struct reader (same observable tokens).
static void ReadWordBuffered(char *word, struct reader *r) {
  int a = 0, ch;
  while (!r->eof) {
    ch = reader_getc(r);
    if (ch < 0) break;                       // end of file
    if (ch == 13) continue;
    if ((ch == ' ') || (ch == '\t') || (ch == '\n')) {
      if (a > 0) {
        if (ch == '\n') r->pos--;   // equivalent to ungetc: next call emits </s>
        break;
      }
      if (ch == '\n') {
        strcpy(word, (char *)"</s>");
        return;
      } else continue;
    }
    word[a] = (char)ch;
    a++;
    if (a >= MAX_STRING - 1) a--;
  }
  word[a] = 0;
}

// Returns hash value of a word
int GetWordHash(char *word) {
  unsigned long long a, hash = 0;
  for (a = 0; a < strlen(word); a++) hash = hash * 257 + word[a];
  hash = hash % vocab_hash_size;
  return hash;
}

// Returns position of a word in the vocabulary; if the word is not found, returns -1
int SearchVocab(char *word) {
  unsigned int hash = GetWordHash(word);
  while (1) {
    if (vocab_hash[hash] == -1) return -1;
    if (!strcmp(word, vocab[vocab_hash[hash]].word)) return vocab_hash[hash];
    hash = (hash + 1) % vocab_hash_size;
  }
  return -1;
}

// Adds a word to the vocabulary
int AddWordToVocab(char *word) {
  unsigned int hash, length = (unsigned int)strlen(word) + 1;
  if (length > MAX_STRING) length = MAX_STRING;
  char *dst = ArenaAlloc(length);
  memcpy(dst, word, length);   // length includes the terminating NUL
  vocab[vocab_size].word = dst;
  vocab[vocab_size].cn = 0;
  vocab_size++;
  // Reallocate memory if needed
  if (vocab_size + 2 >= vocab_max_size) {
    vocab_max_size += 1000;
    vocab = (struct vocab_word *)realloc(vocab, vocab_max_size * sizeof(struct vocab_word));
  }
  // Keep the open-addressing table below 70% load.
  if ((long long)vocab_hash_size * 7 / 10 <= vocab_size && vocab_hash_size < VOCAB_HASH_MAX)
    GrowVocabHash(vocab_hash_size * 2);
  hash = GetWordHash(word);
  while (vocab_hash[hash] != -1) hash = (hash + 1) % vocab_hash_size;
  vocab_hash[hash] = (int)(vocab_size - 1);
  return (int)vocab_size - 1;
}

// Used later for sorting by word counts
int VocabCompare(const void *a, const void *b) {
    return ((struct vocab_word *)b)->cn - ((struct vocab_word *)a)->cn;
}

// Sorts the vocabulary by frequency using word counts
void SortVocab() {
  int a, size;
  // Sort the vocabulary and keep </s> at the first position
  qsort(&vocab[1], vocab_size - 1, sizeof(struct vocab_word), VocabCompare);
  size = vocab_size;
  train_words = 0;
  // After the descending sort every pruned word sits in the tail, so the
  // surviving vocabulary is exactly the prefix [0, vocab_size), as in the
  // original implementation.  Words live in the bump arena, so they are not
  // freed one by one; the whole arena is released after compaction below.
  for (a = 0; a < size; a++) {
    // Words occuring less than min_count times will be discarded from the vocab
    if ((vocab[a].cn < min_count) && (a != 0)) {
      vocab_size--;
    } else {
      train_words += vocab[a].cn;
    }
  }
  // Compact the surviving strings into one tightly-packed buffer so the large
  // temporary arena (which held every one-off token before pruning) can be
  // returned immediately rather than remaining at the RSS high-water mark.
  size_t total = 0;
  for (a = 0; a < vocab_size; a++) total += strlen(vocab[a].word) + 1;
  char *compact = (char *)malloc(total ? total : 1);
  if (compact == NULL) { printf("Memory allocation failed\n"); exit(1); }
  char *wp = compact;
  for (a = 0; a < vocab_size; a++) {
    size_t len = strlen(vocab[a].word) + 1;
    memcpy(wp, vocab[a].word, len);
    vocab[a].word = wp;
    wp += len;
  }
  ArenaFreeAll();
  vocab = (struct vocab_word *)realloc(vocab, (vocab_size + 1) * sizeof(struct vocab_word));
  // Rebuild a tightly-sized hash table over the surviving vocabulary.
  int new_size = VOCAB_HASH_INIT;
  while ((long long)new_size * 7 / 10 <= vocab_size) new_size <<= 1;
  GrowVocabHash(new_size);
  // Huffman code/point storage in two contiguous arrays instead of one malloc
  // per word.  Only indices [0, codelen] are ever used, so the flat layout is
  // behaviourally identical while removing 2*vocab_size small allocations.
  char *all_code = (char *)calloc((size_t)vocab_size * MAX_CODE_LENGTH, sizeof(char));
  int *all_point = (int *)calloc((size_t)vocab_size * MAX_CODE_LENGTH, sizeof(int));
  if (all_code == NULL || all_point == NULL) { printf("Memory allocation failed\n"); exit(1); }
  for (a = 0; a < vocab_size; a++) {
    vocab[a].code = all_code + (size_t)a * MAX_CODE_LENGTH;
    vocab[a].point = all_point + (size_t)a * MAX_CODE_LENGTH;
  }
}

// Create binary Huffman tree using the word counts
// Frequent words will have short uniqe binary codes
void CreateBinaryTree() {
  long long a, b, i, min1i, min2i, pos1, pos2, point[MAX_CODE_LENGTH];
  char code[MAX_CODE_LENGTH];
  long long *count = (long long *)calloc(vocab_size * 2 + 1, sizeof(long long));
  long long *binary = (long long *)calloc(vocab_size * 2 + 1, sizeof(long long));
  long long *parent_node = (long long *)calloc(vocab_size * 2 + 1, sizeof(long long));
  for (a = 0; a < vocab_size; a++) count[a] = vocab[a].cn;
  for (a = vocab_size; a < vocab_size * 2; a++) count[a] = 1e15;
  pos1 = vocab_size - 1;
  pos2 = vocab_size;
  // Following algorithm constructs the Huffman tree by adding one node at a time
  for (a = 0; a < vocab_size - 1; a++) {
    // First, find two smallest nodes 'min1, min2'
    if (pos1 >= 0) {
      if (count[pos1] < count[pos2]) {
        min1i = pos1;
        pos1--;
      } else {
        min1i = pos2;
        pos2++;
      }
    } else {
      min1i = pos2;
      pos2++;
    }
    if (pos1 >= 0) {
      if (count[pos1] < count[pos2]) {
        min2i = pos1;
        pos1--;
      } else {
        min2i = pos2;
        pos2++;
      }
    } else {
      min2i = pos2;
      pos2++;
    }
    count[vocab_size + a] = count[min1i] + count[min2i];
    parent_node[min1i] = vocab_size + a;
    parent_node[min2i] = vocab_size + a;
    binary[min2i] = 1;
  }
  // Now assign binary code to each vocabulary word
  for (a = 0; a < vocab_size; a++) {
    b = a;
    i = 0;
    while (1) {
      code[i] = binary[b];
      point[i] = b;
      i++;
      b = parent_node[b];
      if (b == vocab_size * 2 - 2) break;
    }
    vocab[a].codelen = i;
    vocab[a].point[0] = vocab_size - 2;
    for (b = 0; b < i; b++) {
      vocab[a].code[i - b - 1] = code[b];
      vocab[a].point[i - b] = point[b] - vocab_size;
    }
  }
  free(count);
  free(binary);
  free(parent_node);
}

void LearnVocabFromTrainFile() {
  char word[MAX_STRING];
  struct reader r;
  long long a, i;
  FILE *fin = fopen(train_file, "rb");
  if (fin == NULL) {
    printf("ERROR: training data file not found!\n");
    exit(1);
  }
  reader_init(&r, fin);
  vocab_size = 0;
  AddWordToVocab((char *)"</s>");
  while (1) {
    ReadWordBuffered(word, &r);
    if (r.eof) break;
    train_words++;
    if ((debug_mode > 1) && (train_words % 100000 == 0)) {
      printf("%lldK%c", train_words / 1000, 13);
      fflush(stdout);
    }
    i = SearchVocab(word);
    if (i == -1) {
      a = AddWordToVocab(word);
      vocab[a].cn = 1;
    } else vocab[i].cn++;
  }
  SortVocab();
  if (debug_mode > 0) {
    printf("Vocab size: %lld\n", vocab_size);
    printf("Words in train file: %lld\n", train_words);
  }
  fseek(fin, 0, SEEK_END);
  file_size = ftell(fin);
  fclose(fin);
}

void SaveVocab() {
  long long i;
  FILE *fo = fopen(save_vocab_file, "wb");
  for (i = 0; i < vocab_size; i++) fprintf(fo, "%s %lld\n", vocab[i].word, vocab[i].cn);
  fclose(fo);
}

void ReadVocab() {
  long long a, i = 0;
  char c;
  char word[MAX_STRING];
  FILE *fin = fopen(read_vocab_file, "rb");
  if (fin == NULL) {
    printf("Vocabulary file not found\n");
    exit(1);
  }
  vocab_size = 0;
  while (1) {
    ReadWord(word, fin);
    if (feof(fin)) break;
    a = AddWordToVocab(word);
    fscanf(fin, "%lld%c", &vocab[a].cn, &c);
    i++;
  }
  SortVocab();
  if (debug_mode > 0) {
    printf("Vocab size: %lld\n", vocab_size);
    printf("Words in train file: %lld\n", train_words);
  }
  fin = fopen(train_file, "rb");
  if (fin == NULL) {
    printf("ERROR: training data file not found!\n");
    exit(1);
  }
  fseek(fin, 0, SEEK_END);
  file_size = ftell(fin);
  fclose(fin);
}

// Second pass over the corpus: resolve every token to its vocabulary index once
// and reuse the result for every training iteration instead of re-reading and
// re-hashing the file each epoch.
void BuildTrainStream() {
  char word[MAX_STRING];
  struct reader r;
  long long cap = train_words > 0 ? train_words + 1 : 1024;
  train_stream = (int *)malloc((size_t)cap * sizeof(int));
  if (train_stream == NULL) { printf("Memory allocation failed\n"); exit(1); }
  train_stream_size = 0;
  FILE *fin = fopen(train_file, "rb");
  if (fin == NULL) {
    printf("ERROR: training data file not found!\n");
    exit(1);
  }
  reader_init(&r, fin);
  while (1) {
    ReadWordBuffered(word, &r);
    if (r.eof) break;
    int idx = SearchVocab(word);
    if (idx == -1) continue;       // out-of-vocabulary tokens are skipped, as before
    if (train_stream_size >= cap) {
      cap *= 2;
      train_stream = (int *)realloc(train_stream, (size_t)cap * sizeof(int));
      if (train_stream == NULL) { printf("Memory allocation failed\n"); exit(1); }
    }
    train_stream[train_stream_size++] = idx;
  }
  fclose(fin);
  train_stream = (int *)realloc(train_stream, (size_t)(train_stream_size + 1) * sizeof(int));
}

// Precompute the per-word subsampling threshold.  This stores the exact float
// value the original code recomputes for every token on every epoch:
//   ran = (sqrt(cn / (sample * train_words)) + 1)
//         * (sample * train_words) / cn
// On aarch64 float32 arithmetic has no excess precision, so evaluating the same
// expression once and reloading the stored float is bit-for-bit identical.
void BuildSampleTable() {
  if (sample <= 0) { sample_table = NULL; return; }
  sample_table = (real *)malloc((size_t)vocab_size * sizeof(real));
  if (sample_table == NULL) { printf("Memory allocation failed\n"); exit(1); }
  for (long long a = 0; a < vocab_size; a++) {
    sample_table[a] = (sqrt(vocab[a].cn / (sample * train_words)) + 1)
                    * (sample * train_words) / vocab[a].cn;
  }
}

void InitNet() {
  long long a, b;
  unsigned long long next_random = 1;

#ifdef _MSC_VER
  syn0 = _aligned_malloc((long long)vocab_size * layer1_size * sizeof(real), 128);
#else
  a = posix_memalign((void **)&syn0, 128, (long long)vocab_size * layer1_size * sizeof(real));
#endif

  if (syn0 == NULL) {printf("Memory allocation failed\n"); exit(1);}
  if (hs) {
#ifdef _MSC_VER
	  syn1 = _aligned_malloc((long long)vocab_size * layer1_size * sizeof(real), 128);
#else
	  a = posix_memalign((void **)&syn1, 128, (long long)vocab_size * layer1_size * sizeof(real));
#endif
    if (syn1 == NULL) {printf("Memory allocation failed\n"); exit(1);}
    for (a = 0; a < vocab_size; a++) for (b = 0; b < layer1_size; b++)
     syn1[a * layer1_size + b] = 0;
  }
  if (negative>0) {
#ifdef _MSC_VER
	  syn1neg = _aligned_malloc((long long)vocab_size * layer1_size * sizeof(real), 128);
#else
	  a = posix_memalign((void **)&syn1neg, 128, (long long)vocab_size * layer1_size * sizeof(real));
#endif

    if (syn1neg == NULL) {printf("Memory allocation failed\n"); exit(1);}
    for (a = 0; a < vocab_size; a++) for (b = 0; b < layer1_size; b++)
     syn1neg[a * layer1_size + b] = 0;
  }
  for (a = 0; a < vocab_size; a++) for (b = 0; b < layer1_size; b++) {
    next_random = next_random * (unsigned long long)25214903917 + 11;
    syn0[a * layer1_size + b] = (((next_random & 0xFFFF) / (real)65536) - 0.5) / layer1_size;
  }
  CreateBinaryTree();
}

// Replaces InitUnigramTable().  Builds the step-function boundaries of the
// original 1e8-entry table using the same floating point accumulation, plus a
// small direct-mapped hint table so lookups stay O(1).
void InitUnigramTable() {
  long long a, i;
  double train_words_pow = 0;
  double d1, power = 0.75;
  for (a = 0; a < vocab_size; a++) train_words_pow += pow(vocab[a].cn, power);
  unigram_boundary = (long long *)malloc((size_t)vocab_size * sizeof(long long));
  unigram_hint = (int *)malloc(UNIGRAM_HINT_SIZE * sizeof(int));
  if (unigram_boundary == NULL || unigram_hint == NULL) {
    printf("Memory allocation failed\n"); exit(1);
  }
  i = 0;
  d1 = pow(vocab[i].cn, power) / train_words_pow;
  unigram_boundary[0] = 0;
  for (i = 1; i < vocab_size; i++) {
    long long a0 = (long long)(d1 * (double)UNIGRAM_TABLE_SIZE) + 1;
    while (a0 < UNIGRAM_TABLE_SIZE &&
           a0 / (double)UNIGRAM_TABLE_SIZE <= d1) a0++;
    long long first = a0 + 1;   // the original assigns the slot before advancing i
    if (first > UNIGRAM_TABLE_SIZE) first = UNIGRAM_TABLE_SIZE;
    unigram_boundary[i] = first;
    d1 += pow(vocab[i].cn, power) / train_words_pow;
  }
  // Hint[k] = largest word index whose boundary is <= the start of bucket k.
  long long j = 0;
  for (a = 0; a < UNIGRAM_HINT_SIZE; a++) {
    long long slot = a * UNIGRAM_HINT_WIDTH;
    if (slot > UNIGRAM_TABLE_SIZE) slot = UNIGRAM_TABLE_SIZE;
    while (j + 1 < vocab_size && unigram_boundary[j + 1] <= slot) j++;
    unigram_hint[a] = (int)j;
  }
}

// Returns the same word the original table[z % 1e8] would hold.
static inline int UnigramLookup(unsigned long long z) {
  z %= (unsigned long long)UNIGRAM_TABLE_SIZE;
  long long h = z >> UNIGRAM_HINT_SHIFT;
  int lo = unigram_hint[h];
  // Fast path: if no word boundary falls inside this hint bucket, every slot
  // in the bucket maps to the same word, so the answer is known directly.
  // This returns exactly what the binary search below would return.
  if (h + 1 < UNIGRAM_HINT_SIZE && unigram_hint[h + 1] == lo) return lo;
  int hi;
  if (h + 1 < UNIGRAM_HINT_SIZE) hi = unigram_hint[h + 1] + 1;
  else hi = (int)vocab_size - 1;
  if (hi > (int)vocab_size - 1) hi = (int)vocab_size - 1;
  if (lo > hi) lo = 0;
  // binary search for the largest j with unigram_boundary[j] <= z
  int ans = lo;
  while (lo <= hi) {
    int mid = (lo + hi) >> 1;
    if (unigram_boundary[mid] <= (long long)z) { ans = mid; lo = mid + 1; }
    else hi = mid - 1;
  }
  if (ans >= vocab_size) ans = (int)vocab_size - 1;
  return ans;
}

void *TrainModelThread(void *id) {
  long long a, b, d, cw, word, last_word, sentence_length = 0, sentence_position = 0;
  long long sen[MAX_SENTENCE_LENGTH + 1];
  long long l1, l2, c, target, label, local_iter = iter;
  unsigned long long next_random = (long long)id;
  real f, g;
  clock_t now;
  real *neu1 = (real *)calloc(layer1_size, sizeof(real));
  real *neu1e = (real *)calloc(layer1_size, sizeof(real));

  // Partition the pre-tokenized stream.  With one thread the whole stream is
  // used, preserving the original single-threaded execution order exactly.
  long long stream_start, stream_end, stream_pos;
  if (num_threads <= 1) {
    stream_start = 0;
    stream_end = train_stream_size;
  } else {
    long long nominal = train_stream_size / (long long)num_threads * (long long)id;
    stream_start = nominal;
    // align every partition to a sentence boundary (index 0)
    if ((long long)id > 0) {
      while (stream_start < train_stream_size && train_stream[stream_start] != 0)
        stream_start++;
      if (stream_start < train_stream_size) stream_start++;
    }
    if ((long long)id + 1 == num_threads) {
      stream_end = train_stream_size;
    } else {
      stream_end = train_stream_size / (long long)num_threads * ((long long)id + 1);
      while (stream_end < train_stream_size && train_stream[stream_end] != 0)
        stream_end++;
    }
  }
  stream_pos = stream_start;
  long long word_count = 0, last_word_count = 0;
  // Mirrors the original feof-based loop: an epoch ends only when a read runs
  // past the end of the partition.  Hitting a sentence boundary (word == 0) is
  // a normal break and the sentence just built is still trained, even if it is
  // the final sentence in the stream.
  int hit_eof = 0;

  while (1) {
    if (word_count - last_word_count > 10000) {
      word_count_actual += word_count - last_word_count;
      last_word_count = word_count;
      if ((debug_mode > 1)) {
        now=clock();
        printf("%cAlpha: %f  Progress: %.2f%%  Words/thread/sec: %.2fk  ", 13, alpha,
         word_count_actual / (real)(iter * train_words + 1) * 100,
         word_count_actual / ((real)(now - start + 1) / (real)CLOCKS_PER_SEC * 1000));
        fflush(stdout);
      }
      alpha = starting_alpha * (1 - word_count_actual / (real)(iter * train_words + 1));
      if (alpha < starting_alpha * 0.0001) alpha = starting_alpha * 0.0001;
    }
    if (sentence_length == 0) {
      hit_eof = 0;
      while (1) {
        if (stream_pos >= stream_end) { hit_eof = 1; break; }
        word = train_stream[stream_pos++];
        word_count++;
        if (word == 0) break;
        // The subsampling randomly discards frequent words while keeping the ranking same
        if (sample > 0) {
          real ran = sample_table[word];
          next_random = next_random * (unsigned long long)25214903917 + 11;
          if (ran < (next_random & 0xFFFF) / (real)65536) continue;
        }
        sen[sentence_length] = word;
        sentence_length++;
        if (sentence_length >= MAX_SENTENCE_LENGTH) break;
      }
      sentence_position = 0;
    }
    if (hit_eof || (word_count > train_words / num_threads)) {
      word_count_actual += word_count - last_word_count;
      local_iter--;
      if (local_iter == 0) break;
      word_count = 0;
      last_word_count = 0;
      sentence_length = 0;
      stream_pos = stream_start;
      hit_eof = 0;
      continue;
    }
    word = sen[sentence_position];
    if (word == -1) continue;
    // In skip-gram neu1 is never read, and neu1e is re-zeroed per context pair
    // below, so these per-target clears are dead stores for cbow == 0.
    if (cbow) {
      for (c = 0; c < layer1_size; c++) neu1[c] = 0;
      for (c = 0; c < layer1_size; c++) neu1e[c] = 0;
    }
    next_random = next_random * (unsigned long long)25214903917 + 11;
    b = next_random % window;
    if (cbow) {  //train the cbow architecture
      // in -> hidden
      cw = 0;
      for (a = b; a < window * 2 + 1 - b; a++) if (a != window) {
        c = sentence_position - window + a;
        if (c < 0) continue;
        if (c >= sentence_length) continue;
        last_word = sen[c];
        if (last_word == -1) continue;
        for (c = 0; c < layer1_size; c++) neu1[c] += syn0[c + last_word * layer1_size];
        cw++;
      }
      if (cw) {
        for (c = 0; c < layer1_size; c++) neu1[c] /= cw;
        if (hs) for (d = 0; d < vocab[word].codelen; d++) {
          f = 0;
          l2 = vocab[word].point[d] * layer1_size;
          // Propagate hidden -> output
          for (c = 0; c < layer1_size; c++) f += neu1[c] * syn1[c + l2];
          if (f <= -MAX_EXP) continue;
          else if (f >= MAX_EXP) continue;
          else f = expTable[(int)((f + MAX_EXP) * (EXP_TABLE_SIZE / MAX_EXP / 2))];
          // 'g' is the gradient multiplied by the learning rate
          g = (1 - vocab[word].code[d] - f) * alpha;
          // Fused independent element-wise AXPY pair (distinct arrays): the
          // per-element float operations and their results are unchanged.
          for (c = 0; c < layer1_size; c++) {
            neu1e[c] += g * syn1[c + l2];
            syn1[c + l2] += g * neu1[c];
          }
        }
        // NEGATIVE SAMPLING
        if (negative > 0) for (d = 0; d < negative + 1; d++) {
          if (d == 0) {
            target = word;
            label = 1;
          } else {
            next_random = next_random * (unsigned long long)25214903917 + 11;
            target = UnigramLookup(next_random >> 16);
            if (target == 0) target = next_random % (vocab_size - 1) + 1;
            if (target == word) continue;
            label = 0;
          }
          l2 = target * layer1_size;
          f = 0;
          for (c = 0; c < layer1_size; c++) f += neu1[c] * syn1neg[c + l2];
          if (f > MAX_EXP) g = (label - 1) * alpha;
          else if (f < -MAX_EXP) g = (label - 0) * alpha;
          else g = (label - expTable[(int)((f + MAX_EXP) * (EXP_TABLE_SIZE / MAX_EXP / 2))]) * alpha;
          // Fused independent element-wise AXPY pair (distinct arrays).
          for (c = 0; c < layer1_size; c++) {
            neu1e[c] += g * syn1neg[c + l2];
            syn1neg[c + l2] += g * neu1[c];
          }
        }
        // hidden -> in
        for (a = b; a < window * 2 + 1 - b; a++) if (a != window) {
          c = sentence_position - window + a;
          if (c < 0) continue;
          if (c >= sentence_length) continue;
          last_word = sen[c];
          if (last_word == -1) continue;
          for (c = 0; c < layer1_size; c++) syn0[c + last_word * layer1_size] += neu1e[c];
        }
      }
    } else {  //train skip-gram
      for (a = b; a < window * 2 + 1 - b; a++) if (a != window) {
        c = sentence_position - window + a;
        if (c < 0) continue;
        if (c >= sentence_length) continue;
        last_word = sen[c];
        if (last_word == -1) continue;
        l1 = last_word * layer1_size;
        for (c = 0; c < layer1_size; c++) neu1e[c] = 0;
        // HIERARCHICAL SOFTMAX
        if (hs) for (d = 0; d < vocab[word].codelen; d++) {
          f = 0;
          l2 = vocab[word].point[d] * layer1_size;
          // Propagate hidden -> output
          for (c = 0; c < layer1_size; c++) f += syn0[c + l1] * syn1[c + l2];
          if (f <= -MAX_EXP) continue;
          else if (f >= MAX_EXP) continue;
          else f = expTable[(int)((f + MAX_EXP) * (EXP_TABLE_SIZE / MAX_EXP / 2))];
          // 'g' is the gradient multiplied by the learning rate
          g = (1 - vocab[word].code[d] - f) * alpha;
          // Fused independent element-wise AXPY pair (distinct arrays).
          for (c = 0; c < layer1_size; c++) {
            neu1e[c] += g * syn1[c + l2];
            syn1[c + l2] += g * syn0[c + l1];
          }
        }
        // NEGATIVE SAMPLING
        if (negative > 0) for (d = 0; d < negative + 1; d++) {
          if (d == 0) {
            target = word;
            label = 1;
          } else {
            next_random = next_random * (unsigned long long)25214903917 + 11;
            target = UnigramLookup(next_random >> 16);
            if (target == 0) target = next_random % (vocab_size - 1) + 1;
            if (target == word) continue;
            label = 0;
          }
          l2 = target * layer1_size;
          f = 0;
          for (c = 0; c < layer1_size; c++) f += syn0[c + l1] * syn1neg[c + l2];
          if (f > MAX_EXP) g = (label - 1) * alpha;
          else if (f < -MAX_EXP) g = (label - 0) * alpha;
          else g = (label - expTable[(int)((f + MAX_EXP) * (EXP_TABLE_SIZE / MAX_EXP / 2))]) * alpha;
          // Fused pair of independent element-wise AXPY loops (distinct arrays,
          // no aliasing): identical per-element float results, one loop instead of two.
          for (c = 0; c < layer1_size; c++) {
            neu1e[c] += g * syn1neg[c + l2];
            syn1neg[c + l2] += g * syn0[c + l1];
          }
        }
        // Learn weights input -> hidden
        for (c = 0; c < layer1_size; c++) syn0[c + l1] += neu1e[c];
      }
    }
    sentence_position++;
    if (sentence_position >= sentence_length) {
      sentence_length = 0;
      continue;
    }
  }
  free(neu1);
  free(neu1e);
#ifdef _MSC_VER
_endthreadex(0);
#else
  pthread_exit(NULL);
#endif
}

#ifdef _MSC_VER
DWORD WINAPI TrainModelThread_win(LPVOID tid){
	TrainModelThread(tid);
	return 0;
}
#endif

void TrainModel() {
  long a, b, c, d;
  FILE *fo;
  printf("Starting training using file %s\n", train_file);
  starting_alpha = alpha;
  if (read_vocab_file[0] != 0) ReadVocab(); else LearnVocabFromTrainFile();
  if (save_vocab_file[0] != 0) SaveVocab();
  if (output_file[0] == 0) return;
  BuildTrainStream();
  BuildSampleTable();
  InitNet();
  if (negative > 0) InitUnigramTable();
  start = clock();

#ifdef _MSC_VER
	HANDLE *pt = (HANDLE *)malloc(num_threads * sizeof(HANDLE));
	for (int i = 0; i < num_threads; i++){
		pt[i] = (HANDLE)_beginthreadex(NULL, 0, TrainModelThread_win, (void *)i, 0, NULL);
	}
	WaitForMultipleObjects(num_threads, pt, TRUE, INFINITE);
	for (int i = 0; i < num_threads; i++){
		CloseHandle(pt[i]);
	}
	free(pt);
#else
  pthread_t *pt = (pthread_t *)malloc(num_threads * sizeof(pthread_t));
  for (a = 0; a < num_threads; a++) pthread_create(&pt[a], NULL, TrainModelThread, (void *)a);
  for (a = 0; a < num_threads; a++) pthread_join(pt[a], NULL);
  free(pt);
#endif

  fo = fopen(output_file, "wb");
  if (classes == 0) {
    // Save the word vectors
    fprintf(fo, "%lld %lld\n", vocab_size, layer1_size);
    for (a = 0; a < vocab_size; a++) {
      fprintf(fo, "%s ", vocab[a].word);
      if (binary) for (b = 0; b < layer1_size; b++) fwrite(&syn0[a * layer1_size + b], sizeof(real), 1, fo);
      else for (b = 0; b < layer1_size; b++) fprintf(fo, "%lf ", syn0[a * layer1_size + b]);
      fprintf(fo, "\n");
    }
  } else {
    // Run K-means on the word vectors
    int clcn = classes, iter = 10, closeid;
    int *centcn = (int *)malloc(classes * sizeof(int));
    int *cl = (int *)calloc(vocab_size, sizeof(int));
    real closev, x;
    real *cent = (real *)calloc(classes * layer1_size, sizeof(real));
    for (a = 0; a < vocab_size; a++) cl[a] = a % clcn;
    for (a = 0; a < iter; a++) {
      for (b = 0; b < clcn * layer1_size; b++) cent[b] = 0;
      for (b = 0; b < clcn; b++) centcn[b] = 1;
      for (c = 0; c < vocab_size; c++) {
        for (d = 0; d < layer1_size; d++) cent[layer1_size * cl[c] + d] += syn0[c * layer1_size + d];
        centcn[cl[c]]++;
      }
      for (b = 0; b < clcn; b++) {
        closev = 0;
        for (c = 0; c < layer1_size; c++) {
          cent[layer1_size * b + c] /= centcn[b];
          closev += cent[layer1_size * b + c] * cent[layer1_size * b + c];
        }
        closev = sqrt(closev);
        for (c = 0; c < layer1_size; c++) cent[layer1_size * b + c] /= closev;
      }
      for (c = 0; c < vocab_size; c++) {
        closev = -10;
        closeid = 0;
        for (d = 0; d < clcn; d++) {
          x = 0;
          for (b = 0; b < layer1_size; b++) x += cent[layer1_size * d + b] * syn0[c * layer1_size + b];
          if (x > closev) {
            closev = x;
            closeid = d;
          }
        }
        cl[c] = closeid;
      }
    }
    // Save the K-means classes
    for (a = 0; a < vocab_size; a++) fprintf(fo, "%s %d\n", vocab[a].word, cl[a]);
    free(centcn);
    free(cent);
    free(cl);
  }
  fclose(fo);
}

int ArgPos(char *str, int argc, char **argv) {
  int a;
  for (a = 1; a < argc; a++) if (!strcmp(str, argv[a])) {
    if (a == argc - 1) {
      printf("Argument missing for %s\n", str);
      exit(1);
    }
    return a;
  }
  return -1;
}

int main(int argc, char **argv) {
  int i;
  if (argc == 1) {
    printf("WORD VECTOR estimation toolkit v 0.1c\n\n");
    printf("Options:\n");
    printf("Parameters for training:\n");
    printf("\t-train <file>\n");
    printf("\t\tUse text data from <file> to train the model\n");
    printf("\t-output <file>\n");
    printf("\t\tUse <file> to save the resulting word vectors / word clusters\n");
    printf("\t-size <int>\n");
    printf("\t\tSet size of word vectors; default is 100\n");
    printf("\t-window <int>\n");
    printf("\t\tSet max skip length between words; default is 5\n");
    printf("\t-sample <float>\n");
    printf("\t\tSet threshold for occurrence of words. Those that appear with higher frequency in the training data\n");
    printf("\t\twill be randomly down-sampled; default is 1e-3, useful range is (0, 1e-5)\n");
    printf("\t-hs <int>\n");
    printf("\t\tUse Hierarchical Softmax; default is 0 (not used)\n");
    printf("\t-negative <int>\n");
    printf("\t\tNumber of negative examples; default is 5, common values are 3 - 10 (0 = not used)\n");
    printf("\t-threads <int>\n");
    printf("\t\tUse <int> threads (default 12)\n");
    printf("\t-iter <int>\n");
    printf("\t\tRun more training iterations (default 5)\n");
    printf("\t-min-count <int>\n");
    printf("\t\tThis will discard words that appear less than <int> times; default 5\n");
    printf("\t-alpha <float>\n");
    printf("\t\tSet the starting learning rate; default is 0.025 for skip-gram and 0.05 for CBOW\n");
    printf("\t-classes <int>\n");
    printf("\t\tOutput word classes rather than word vectors; default number of classes is 0 (vectors are written)\n");
    printf("\t-debug <int>\n");
    printf("\t\tSet debug mode (default = 2 = more info during training)\n");
    printf("\t-binary <int>\n");
    printf("\t\tSave the resulting vectors in binary moded; default is 0 (off)\n");
    printf("\t-save-vocab <file>\n");
    printf("\t\tThe vocabulary will be saved to <file>\n");
    printf("\t-read-vocab <file>\n");
    printf("\t\tThe vocabulary will be read from <file>, not constructed from the training data\n");
    printf("\t-cbow <int>\n");
    printf("\t\tUse the continuous bag of words model; default is 1 (use 0 for skip-gram model)\n");
    printf("\nExamples:\n");
    printf("./word2vec -train data.txt -output vec.txt -size 200 -window 5 -sample 1e-4 -negative 5 -hs 0 -binary 0 -cbow 1 -iter 3\n\n");
    return 0;
  }
  output_file[0] = 0;
  save_vocab_file[0] = 0;
  read_vocab_file[0] = 0;
  if ((i = ArgPos((char *)"-size", argc, argv)) > 0) layer1_size = atoi(argv[i + 1]);
  if ((i = ArgPos((char *)"-train", argc, argv)) > 0) strcpy(train_file, argv[i + 1]);
  if ((i = ArgPos((char *)"-save-vocab", argc, argv)) > 0) strcpy(save_vocab_file, argv[i + 1]);
  if ((i = ArgPos((char *)"-read-vocab", argc, argv)) > 0) strcpy(read_vocab_file, argv[i + 1]);
  if ((i = ArgPos((char *)"-debug", argc, argv)) > 0) debug_mode = atoi(argv[i + 1]);
  if ((i = ArgPos((char *)"-binary", argc, argv)) > 0) binary = atoi(argv[i + 1]);
  if ((i = ArgPos((char *)"-cbow", argc, argv)) > 0) cbow = atoi(argv[i + 1]);
  if (cbow) alpha = 0.05;
  if ((i = ArgPos((char *)"-alpha", argc, argv)) > 0) alpha = atof(argv[i + 1]);
  if ((i = ArgPos((char *)"-output", argc, argv)) > 0) strcpy(output_file, argv[i + 1]);
  if ((i = ArgPos((char *)"-window", argc, argv)) > 0) window = atoi(argv[i + 1]);
  if ((i = ArgPos((char *)"-sample", argc, argv)) > 0) sample = atof(argv[i + 1]);
  if ((i = ArgPos((char *)"-hs", argc, argv)) > 0) hs = atoi(argv[i + 1]);
  if ((i = ArgPos((char *)"-negative", argc, argv)) > 0) negative = atoi(argv[i + 1]);
  if ((i = ArgPos((char *)"-threads", argc, argv)) > 0) num_threads = atoi(argv[i + 1]);
  if ((i = ArgPos((char *)"-iter", argc, argv)) > 0) iter = atoi(argv[i + 1]);
  if ((i = ArgPos((char *)"-min-count", argc, argv)) > 0) min_count = atoi(argv[i + 1]);
  if ((i = ArgPos((char *)"-classes", argc, argv)) > 0) classes = atoi(argv[i + 1]);
  vocab = (struct vocab_word *)calloc(vocab_max_size, sizeof(struct vocab_word));
  vocab_hash = (int *)malloc((size_t)vocab_hash_size * sizeof(int));
  for (i = 0; i < vocab_hash_size; i++) vocab_hash[i] = -1;
  expTable = (real *)malloc((EXP_TABLE_SIZE + 1) * sizeof(real));
  for (i = 0; i < EXP_TABLE_SIZE; i++) {
    expTable[i] = exp((i / (real)EXP_TABLE_SIZE * 2 - 1) * MAX_EXP); // Precompute the exp() table
    expTable[i] = expTable[i] / (expTable[i] + 1);                   // Precompute f(x) = x / (x + 1)
  }
  TrainModel();
  return 0;
}
