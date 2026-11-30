/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include <fmt/core.h>
#include <folly/logging/xlog.h>
#include <folly/portability/GTest.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "watchman/thirdparty/libart/src/art.h"

static FILE* open_test_file(const char* name) {
  FILE* f = fopen(name, "r");
  char altname[1024];

  if (f) {
    return f;
  }

#ifdef WATCHMAN_TEST_SRC_DIR
  snprintf(altname, sizeof(altname), "%s/%s", WATCHMAN_TEST_SRC_DIR, name);
  f = fopen(altname, "r");
  if (f) {
    return f;
  }
#endif

  snprintf(altname, sizeof(altname), "watchman/%s", name);
  f = fopen(altname, "r");
  if (f) {
    return f;
  }
  throw std::runtime_error(fmt::format("can't find test data file {}", name));
}

TEST(Art, insert) {
  art_tree<uintptr_t> t;
  int len;
  char buf[512];
  FILE* f = open_test_file("watchman/thirdparty/libart/tests/words.txt");
  uintptr_t line = 1;

  while (fgets(buf, sizeof buf, f)) {
    len = (int)strlen(buf);
    buf[len - 1] = '\0';
    t.insert(buf, line);
    EXPECT_EQ(t.size(), line) << "art_size didn't match current line no";
    line++;
  }
}

TEST(Art, insert_verylong) {
  art_tree<void*> t;

  unsigned char key1[300] = {
      16,  0,   0,   0,   7,   10,  0,   0,   0,   2,   17,  10,  0,   0,
      0,   120, 10,  0,   0,   0,   120, 10,  0,   0,   0,   216, 10,  0,
      0,   0,   202, 10,  0,   0,   0,   194, 10,  0,   0,   0,   224, 10,
      0,   0,   0,   230, 10,  0,   0,   0,   210, 10,  0,   0,   0,   206,
      10,  0,   0,   0,   208, 10,  0,   0,   0,   232, 10,  0,   0,   0,
      124, 10,  0,   0,   0,   124, 2,   16,  0,   0,   0,   2,   12,  185,
      89,  44,  213, 251, 173, 202, 211, 95,  185, 89,  110, 118, 251, 173,
      202, 199, 101, 0,   8,   18,  182, 92,  236, 147, 171, 101, 150, 195,
      112, 185, 218, 108, 246, 139, 164, 234, 195, 58,  177, 0,   8,   16,
      0,   0,   0,   2,   12,  185, 89,  44,  213, 251, 173, 202, 211, 95,
      185, 89,  110, 118, 251, 173, 202, 199, 101, 0,   8,   18,  180, 93,
      46,  151, 9,   212, 190, 95,  102, 178, 217, 44,  178, 235, 29,  190,
      218, 8,   16,  0,   0,   0,   2,   12,  185, 89,  44,  213, 251, 173,
      202, 211, 95,  185, 89,  110, 118, 251, 173, 202, 199, 101, 0,   8,
      18,  180, 93,  46,  151, 9,   212, 190, 95,  102, 183, 219, 229, 214,
      59,  125, 182, 71,  108, 180, 220, 238, 150, 91,  117, 150, 201, 84,
      183, 128, 8,   16,  0,   0,   0,   2,   12,  185, 89,  44,  213, 251,
      173, 202, 211, 95,  185, 89,  110, 118, 251, 173, 202, 199, 101, 0,
      8,   18,  180, 93,  46,  151, 9,   212, 190, 95,  108, 176, 217, 47,
      50,  219, 61,  134, 207, 97,  151, 88,  237, 246, 208, 8,   18,  255,
      255, 255, 219, 191, 198, 134, 5,   223, 212, 72,  44,  208, 250, 180,
      14,  1,   0,   0,   8,   '\0'};
  unsigned char key2[303] = {
      16,  0,   0,   0,   7,   10,  0,   0,   0,   2,   17,  10,  0,   0,   0,
      120, 10,  0,   0,   0,   120, 10,  0,   0,   0,   216, 10,  0,   0,   0,
      202, 10,  0,   0,   0,   194, 10,  0,   0,   0,   224, 10,  0,   0,   0,
      230, 10,  0,   0,   0,   210, 10,  0,   0,   0,   206, 10,  0,   0,   0,
      208, 10,  0,   0,   0,   232, 10,  0,   0,   0,   124, 10,  0,   0,   0,
      124, 2,   16,  0,   0,   0,   2,   12,  185, 89,  44,  213, 251, 173, 202,
      211, 95,  185, 89,  110, 118, 251, 173, 202, 199, 101, 0,   8,   18,  182,
      92,  236, 147, 171, 101, 150, 195, 112, 185, 218, 108, 246, 139, 164, 234,
      195, 58,  177, 0,   8,   16,  0,   0,   0,   2,   12,  185, 89,  44,  213,
      251, 173, 202, 211, 95,  185, 89,  110, 118, 251, 173, 202, 199, 101, 0,
      8,   18,  180, 93,  46,  151, 9,   212, 190, 95,  102, 178, 217, 44,  178,
      235, 29,  190, 218, 8,   16,  0,   0,   0,   2,   12,  185, 89,  44,  213,
      251, 173, 202, 211, 95,  185, 89,  110, 118, 251, 173, 202, 199, 101, 0,
      8,   18,  180, 93,  46,  151, 9,   212, 190, 95,  102, 183, 219, 229, 214,
      59,  125, 182, 71,  108, 180, 220, 238, 150, 91,  117, 150, 201, 84,  183,
      128, 8,   16,  0,   0,   0,   3,   12,  185, 89,  44,  213, 251, 133, 178,
      195, 105, 183, 87,  237, 150, 155, 165, 150, 229, 97,  182, 0,   8,   18,
      161, 91,  239, 50,  10,  61,  150, 223, 114, 179, 217, 64,  8,   12,  186,
      219, 172, 150, 91,  53,  166, 221, 101, 178, 0,   8,   18,  255, 255, 255,
      219, 191, 198, 134, 5,   208, 212, 72,  44,  208, 250, 180, 14,  1,   0,
      0,   8,   '\0'};

  t.insert(std::string(reinterpret_cast<char*>(key1), 299), (void*)key1);
  t.insert(std::string(reinterpret_cast<char*>(key2), 302), (void*)key2);
  t.insert(std::string(reinterpret_cast<char*>(key2), 302), (void*)key2);
  EXPECT_TRUE(t.size() == 2);
}

TEST(Art, insert_search) {
  art_tree<uintptr_t> t;
  int len;
  char buf[512];
  FILE* f = open_test_file("watchman/thirdparty/libart/tests/words.txt");
  uintptr_t line = 1;

  while (fgets(buf, sizeof buf, f)) {
    len = (int)strlen(buf);
    buf[len - 1] = '\0';
    t.insert(std::string(buf), line);
    line++;
  }

  // Seek back to the start
  fseek(f, 0, SEEK_SET);

  // Search for each line
  line = 1;
  while (fgets(buf, sizeof buf, f)) {
    len = (int)strlen(buf);
    buf[len - 1] = '\0';

    {
      uintptr_t val = *t.search(buf);
      EXPECT_EQ(line, val) << "Line: " << line << " Val: " << val
                           << " Str: " << buf;
    }
    line++;
  }

  // Check the minimum
  auto l = t.minimum();
  EXPECT_TRUE(l && l->key == "A");

  // Check the maximum
  l = t.maximum();
  EXPECT_TRUE(l && l->key == "zythum");
}

TEST(Art, insert_delete) {
  art_tree<uintptr_t> t;
  int len;
  char buf[512];
  FILE* f = open_test_file("watchman/thirdparty/libart/tests/words.txt");

  uintptr_t line = 1, nlines;
  while (fgets(buf, sizeof buf, f)) {
    len = (int)strlen(buf);
    buf[len - 1] = '\0';
    t.insert(buf, line);
    line++;
  }

  nlines = line - 1;

  // Seek back to the start
  fseek(f, 0, SEEK_SET);

  // Search for each line
  line = 1;
  while (fgets(buf, sizeof buf, f)) {
    uintptr_t val;
    len = (int)strlen(buf);
    buf[len - 1] = '\0';

    // Search first, ensure all entries still
    // visible
    val = *t.search(buf);
    EXPECT_EQ(line, val) << "Line: " << line << " Val: " << val
                         << " Str: " << buf;

    // Delete, should get lineno back
    EXPECT_TRUE(t.erase(buf))
        << "failed to erase line " << line << " str: " << buf;

    // Check the size
    EXPECT_EQ(t.size(), nlines - line) << "bad size after delete";
    line++;
  }

  // Check the minimum and maximum
  EXPECT_TRUE(!t.minimum());
  EXPECT_TRUE(!t.maximum());
}

TEST(Art, insert_iter) {
  art_tree<uintptr_t> t;

  int len;
  char buf[512];
  FILE* f = open_test_file("watchman/thirdparty/libart/tests/words.txt");

  uint64_t xor_mask = 0;
  uintptr_t lineno = 1, nlines;
  while (fgets(buf, sizeof buf, f)) {
    len = (int)strlen(buf);
    buf[len - 1] = '\0';
    t.insert(buf, lineno);

    xor_mask ^= (lineno * (buf[0] + len - 1));
    lineno++;
  }
  nlines = lineno - 1;

  {
    uint64_t out[] = {0, 0};
    EXPECT_TRUE(t.iter([&out](const std::string& key, uintptr_t& line) {
      uint64_t mask = (line * (key[0] + key.size()));
      out[0]++;
      out[1] ^= mask;
      return 0;
    }) == 0);

    EXPECT_TRUE(out[0] == nlines);
    EXPECT_TRUE(out[1] == xor_mask);
  }
}

template <typename T>
struct prefix_data {
  int count;
  int max_count;
  const char** expected;

  int operator()(const std::string& k, T&) {
    EXPECT_TRUE(count < max_count);
    XLOGF(ERR, "Key: {} Expect: {}", k, expected[count]);
    EXPECT_TRUE(memcmp(k.data(), expected[count], k.size()) == 0);
    count++;
    return 0;
  }
};

TEST(Art, iter_prefix) {
  art_tree<void*> t;
  const char* expected2[] = {
      "abc.123.456",
      "api",
      "api.foe.fum",
      "api.foo",
      "api.foo.bar",
      "api.foo.baz"};

  t.insert("api.foo.bar", nullptr);
  t.insert("api.foo.baz", nullptr);
  t.insert("api.foe.fum", nullptr);
  t.insert("abc.123.456", nullptr);
  t.insert("api.foo", nullptr);
  t.insert("api", nullptr);

  {
    // Iterate over api
    const char* expected[] = {
        "api", "api.foe.fum", "api.foo", "api.foo.bar", "api.foo.baz"};
    prefix_data<void*> p = {0, 5, expected};
    EXPECT_TRUE(!t.iterPrefix((unsigned char*)"api", 3, p));
    XLOGF(ERR, "Count: {} Max: {}", p.count, p.max_count);
    EXPECT_TRUE(p.count == p.max_count);
  }

  {
    // Iterate over 'a'
    prefix_data<void*> p2 = {0, 6, expected2};
    EXPECT_TRUE(!t.iterPrefix((unsigned char*)"a", 1, p2));
    EXPECT_TRUE(p2.count == p2.max_count);
  }

  {
    // Check a failed iteration
    prefix_data<void*> p3 = {0, 0, nullptr};
    EXPECT_TRUE(!t.iterPrefix((unsigned char*)"b", 1, p3));
    EXPECT_TRUE(p3.count == 0);
  }

  {
    // Iterate over api.
    const char* expected4[] = {
        "api.foe.fum", "api.foo", "api.foo.bar", "api.foo.baz"};
    prefix_data<void*> p4 = {0, 4, expected4};
    EXPECT_TRUE(!t.iterPrefix((unsigned char*)"api.", 4, p4));
    XLOGF(ERR, "Count: {} Max: {}", p4.count, p4.max_count);
    EXPECT_TRUE(p4.count == p4.max_count);
  }

  {
    // Iterate over api.foo.ba
    const char* expected5[] = {"api.foo.bar"};
    prefix_data<void*> p5 = {0, 1, expected5};
    EXPECT_TRUE(!t.iterPrefix((unsigned char*)"api.foo.bar", 11, p5));
    XLOGF(ERR, "Count: {} Max: {}", p5.count, p5.max_count);
    EXPECT_TRUE(p5.count == p5.max_count);
  }

  // Check a failed iteration on api.end
  {
    prefix_data<void*> p6 = {0, 0, nullptr};
    EXPECT_TRUE(!t.iterPrefix((unsigned char*)"api.end", 7, p6));
    EXPECT_TRUE(p6.count == 0);
  }

  // Iterate over empty prefix
  {
    prefix_data<void*> p7 = {0, 6, expected2};
    EXPECT_TRUE(!t.iterPrefix((unsigned char*)"", 0, p7));
    EXPECT_TRUE(p7.count == p7.max_count);
  }
}

TEST(Art, long_prefix) {
  art_tree<uintptr_t> t;

  t.insert("this:key:has:a:long:prefix:3", 3);
  t.insert("this:key:has:a:long:common:prefix:2", 2);
  t.insert("this:key:has:a:long:common:prefix:1", 1);

  // Search for the keys
  EXPECT_TRUE(1 == *t.search("this:key:has:a:long:common:prefix:1"));
  EXPECT_TRUE(2 == *t.search("this:key:has:a:long:common:prefix:2"));
  EXPECT_TRUE(3 == *t.search("this:key:has:a:long:prefix:3"));

  {
    const char* expected[] = {
        "this:key:has:a:long:common:prefix:1",
        "this:key:has:a:long:common:prefix:2",
        "this:key:has:a:long:prefix:3",
    };
    prefix_data<uintptr_t> p = {0, 3, expected};
    EXPECT_TRUE(!t.iterPrefix((unsigned char*)"this:key:has", 12, p));
    XLOGF(ERR, "Count: {} Max: {}", p.count, p.max_count);
    EXPECT_TRUE(p.count == p.max_count);
  }
}

TEST(Art, prefix) {
  art_tree<void*> t;
  void* v;

  t.insert("food", (void*)"food");
  t.insert("foo", (void*)"foo");
  XLOGF(ERR, "size is now {}", t.size());
  EXPECT_TRUE(t.size() == 2);
  EXPECT_TRUE((v = *t.search("food")) != nullptr);
  XLOGF(ERR, "food lookup yields {}", v);
  EXPECT_TRUE(v && strcmp((char*)v, "food") == 0);

  t.iter([](const std::string& key, void*& value) {
    XLOGF(ERR, "iter leaf: key_len={} {} value={}", key.size(), key, value);
    return 0;
  });

  EXPECT_TRUE((v = *t.search("foo")) != nullptr);
  XLOGF(ERR, "foo lookup yields {}", v);
  EXPECT_TRUE(v && strcmp((char*)v, "foo") == 0);
}

TEST(Art, insert_search_uuid) {
  art_tree<uintptr_t> t;
  int len;
  char buf[512];
  FILE* f = open_test_file("watchman/thirdparty/libart/tests/uuid.txt");
  uintptr_t line = 1;

  while (fgets(buf, sizeof buf, f)) {
    len = (int)strlen(buf);
    buf[len - 1] = '\0';
    t.insert(buf, line);
    line++;
  }

  // Seek back to the start
  fseek(f, 0, SEEK_SET);

  // Search for each line
  line = 1;
  while (fgets(buf, sizeof buf, f)) {
    uintptr_t val;
    len = (int)strlen(buf);
    buf[len - 1] = '\0';

    val = *t.search(buf);
    EXPECT_EQ(line, val) << "Line: " << line << " Val: " << val
                         << " Str: " << buf;
    line++;
  }

  // Check the minimum
  auto l = t.minimum();
  XLOGF(ERR, "minimum is {}", l->key);
  EXPECT_TRUE(l && l->key == "00026bda-e0ea-4cda-8245-522764e9f325");

  // Check the maximum
  l = t.maximum();
  XLOGF(ERR, "maximum is {}", l->key);
  EXPECT_TRUE(l && l->key == "ffffcb46-a92e-4822-82af-a7190f9c1ec5");
}

TEST(Art, erase_at_compressed_prefix_boundaries) {
  // Both compressed prefixes are longer than ART_MAX_PREFIX_LEN, so each node
  // stores only part of its prefix. The root's prefix is `p`; the inner node
  // under 'b' has prefix `q` and a terminator child for p + "b" + q.
  const std::string p(20, 'a');
  const std::string q(15, 'q');
  const std::vector<std::string> keys = {
      p, p + "c", p + "b" + q, p + "b" + q + "x", p + "b" + q + "y"};

  struct Row {
    std::string key;
    bool present;
  };
  const Row rows[] = {
      // Leaf children of the root; the root's prefix ends at depth 20.
      {p.substr(0, 10), false},
      {p.substr(0, 19), false}, // depth == key_len + 1
      {p, true}, // depth == key_len: the terminator child
      {p + "c", true}, // depth == key_len - 1
      {p + "d", false}, // depth == key_len - 1, no child
      // Under the inner node, whose prefix ends at depth 36.
      {p + "b" + q.substr(0, 5), false},
      {p + "b" + q.substr(0, 14), false}, // depth == key_len + 1
      {p + "b" + q, true}, // depth == key_len: the terminator child
      {p + "b" + q + "x", true}, // depth == key_len - 1
      {p + "b" + q + "z", false}, // depth == key_len - 1, no child
  };

  for (const auto& row : rows) {
    SCOPED_TRACE(row.key);
    art_tree<uintptr_t> t;
    for (size_t i = 0; i < keys.size(); ++i) {
      t.insert(keys[i], i);
    }

    // An exact-size heap buffer, so that ASAN reports any read past its end.
    const std::vector<unsigned char> key(row.key.begin(), row.key.end());
    const auto erased = t.erase(key.data(), static_cast<uint32_t>(key.size()));

    EXPECT_EQ(erased != nullptr, row.present);
    EXPECT_EQ(t.size(), keys.size() - (row.present ? 1 : 0));
    for (const auto& k : keys) {
      EXPECT_EQ(t.search(k) != nullptr, k != row.key || !row.present) << k;
    }
  }
}
