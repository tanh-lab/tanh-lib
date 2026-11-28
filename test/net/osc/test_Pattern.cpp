// OSC 1.0 address-pattern matching, and the `//` path wildcard of OSC 1.1.

#include <gtest/gtest.h>
#include <tanh/net/osc/Message.h>

using thl::net::osc::pattern_matches;

TEST(OscPattern, MatchesLiterally) {
    EXPECT_TRUE(pattern_matches("/a/b", "/a/b"));
    EXPECT_FALSE(pattern_matches("/a/b", "/a/c"));
    EXPECT_FALSE(pattern_matches("/a/b", "/a/bc"));
    EXPECT_FALSE(pattern_matches("/a/b", "/a"));
    EXPECT_FALSE(pattern_matches("/a", "/a/b"));
    EXPECT_TRUE(pattern_matches("", ""));
    EXPECT_FALSE(pattern_matches("", "/a"));
}

TEST(OscPattern, QuestionMarkMatchesOneCharacterOfAPart) {
    EXPECT_TRUE(pattern_matches("/a?c", "/abc"));
    EXPECT_FALSE(pattern_matches("/a?c", "/ac"));
    EXPECT_FALSE(pattern_matches("/a?c", "/abbc"));
    EXPECT_FALSE(pattern_matches("/a?c", "/a/c"));
}

TEST(OscPattern, StarMatchesAnySequenceWithinAPart) {
    EXPECT_TRUE(pattern_matches("/a/*", "/a/b"));
    EXPECT_TRUE(pattern_matches("/a/*", "/a/"));
    EXPECT_TRUE(pattern_matches("/a/*", "/a/longer_name"));
    EXPECT_FALSE(pattern_matches("/a/*", "/a/b/c"));
    EXPECT_TRUE(pattern_matches("/*/c", "/a/c"));
    EXPECT_FALSE(pattern_matches("/*/c", "/a/b/c"));
    EXPECT_TRUE(pattern_matches("/a*c", "/ac"));
    EXPECT_TRUE(pattern_matches("/a*c", "/abbbc"));
    EXPECT_FALSE(pattern_matches("/a*c", "/ab/c"));
    EXPECT_FALSE(pattern_matches("/a*c", "/abd"));
    EXPECT_TRUE(pattern_matches("/*a*b*", "/xxaxxbxx"));
    EXPECT_TRUE(pattern_matches("/**", "/abc"));
    EXPECT_TRUE(pattern_matches("/*/*", "/eq/band0"));
    EXPECT_FALSE(pattern_matches("/*/*", "/eq"));
}

TEST(OscPattern, BracketsMatchOneCharacterOfAClass) {
    EXPECT_TRUE(pattern_matches("/band[0-7]", "/band3"));
    EXPECT_FALSE(pattern_matches("/band[0-7]", "/band8"));
    EXPECT_TRUE(pattern_matches("/[abc]", "/b"));
    EXPECT_FALSE(pattern_matches("/[abc]", "/d"));
    EXPECT_TRUE(pattern_matches("/[!abc]", "/d"));
    EXPECT_FALSE(pattern_matches("/[!abc]", "/a"));
    EXPECT_TRUE(pattern_matches("/[!a-c]", "/x"));
    EXPECT_FALSE(pattern_matches("/[!a-c]", "/b"));
    EXPECT_TRUE(pattern_matches("/[a-cx-z]", "/y"));
    // A '-' at the end is itself.
    EXPECT_TRUE(pattern_matches("/[a-]", "/-"));
    EXPECT_TRUE(pattern_matches("/[a-]", "/a"));
    EXPECT_FALSE(pattern_matches("/[a-]", "/b"));
    // A class never matches '/'.
    EXPECT_FALSE(pattern_matches("/a[!x]b", "/a/b"));
    // Unclosed: matches nothing.
    EXPECT_FALSE(pattern_matches("/[abc", "/a"));
}

TEST(OscPattern, BracesMatchOneOfTheStrings) {
    EXPECT_TRUE(pattern_matches("/{foo,bar}", "/foo"));
    EXPECT_TRUE(pattern_matches("/{foo,bar}", "/bar"));
    EXPECT_FALSE(pattern_matches("/{foo,bar}", "/baz"));
    EXPECT_FALSE(pattern_matches("/{foo,bar}", "/foobar"));
    EXPECT_TRUE(pattern_matches("/{a,ab}c", "/abc"));  // the shorter one first does not stop it
    EXPECT_TRUE(pattern_matches("/x{,y}", "/x"));
    EXPECT_TRUE(pattern_matches("/x{,y}", "/xy"));
    EXPECT_TRUE(pattern_matches("/{crank,logic}/*", "/logic/min_take_s"));
    EXPECT_FALSE(pattern_matches("/{foo,bar", "/foo"));
}

TEST(OscPattern, DoubleSlashMatchesAnyNumberOfParts) {
    EXPECT_TRUE(pattern_matches("/param//*", "/param/a"));
    EXPECT_TRUE(pattern_matches("/param//*", "/param/crank/normal_rpm"));
    EXPECT_TRUE(pattern_matches("/param//*", "/param/eq/band0/q"));
    EXPECT_FALSE(pattern_matches("/param//*", "/param"));
    EXPECT_FALSE(pattern_matches("/param//*", "/other/a"));
    EXPECT_FALSE(pattern_matches("/param//*", "/parameter/a"));
    EXPECT_TRUE(pattern_matches("//x", "/x"));
    EXPECT_TRUE(pattern_matches("//x", "/a/b/x"));
    EXPECT_FALSE(pattern_matches("//x", "/a/b/y"));
    EXPECT_TRUE(pattern_matches("/a//c/d", "/a/b/b/c/d"));
}

TEST(OscPattern, TakesTheAddressLiterally) {
    EXPECT_FALSE(pattern_matches("/a", "/*"));
    EXPECT_TRUE(pattern_matches("/*", "/*"));
    EXPECT_TRUE(pattern_matches("/[*]", "/*"));
}
