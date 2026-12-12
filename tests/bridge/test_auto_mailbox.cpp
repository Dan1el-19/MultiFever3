#include <catch2/catch_test_macros.hpp>
#include <string>

#include "mf3/bridge/auto_mailbox.hpp"

using mf3::bridge::AutoMailbox;

TEST_CASE("a disabled mailbox refuses everything", "[auto_mailbox]") {
  AutoMailbox box(false);
  CHECK_FALSE(box.enabled());
  CHECK_FALSE(box.put_job("road id=a"));
  CHECK_FALSE(box.put_result("ok"));
  CHECK_FALSE(box.take_job().has_value());
  CHECK_FALSE(box.take_result().has_value());
}

TEST_CASE("jobs and results are separate first-in first-out queues", "[auto_mailbox]") {
  AutoMailbox box(true);
  REQUIRE(box.put_job("one"));
  REQUIRE(box.put_job("two"));
  REQUIRE(box.put_result("r1"));
  CHECK(box.pending_jobs() == 2U);
  CHECK(box.pending_results() == 1U);
  CHECK(box.take_job().value() == "one");
  CHECK(box.take_result().value() == "r1");
  CHECK(box.take_job().value() == "two");
  CHECK_FALSE(box.take_job().has_value());
  CHECK_FALSE(box.take_result().has_value());
}

TEST_CASE("lines are sanitised and cut", "[auto_mailbox]") {
  CHECK(AutoMailbox::sanitize("a\nb\xC3\xA9") == "a?b??");
  const std::string long_line(5000, 'x');
  CHECK(AutoMailbox::sanitize(long_line).size() == AutoMailbox::kMaxLineBytes);
}

TEST_CASE("a full queue refuses further lines", "[auto_mailbox]") {
  AutoMailbox box(true);
  for (std::size_t i = 0; i < AutoMailbox::kMaxJobs; ++i) {
    REQUIRE(box.put_job("job"));
  }
  CHECK_FALSE(box.put_job("one too many"));
  REQUIRE(box.take_job().has_value());
  CHECK(box.put_job("now it fits"));
}

TEST_CASE("named state slots survive between reads and are bounded", "[auto_mailbox]") {
  AutoMailbox off(false);
  CHECK_FALSE(off.set_state("plan", "x"));
  CHECK_FALSE(off.get_state("plan").has_value());

  AutoMailbox box(true);
  CHECK_FALSE(box.get_state("plan").has_value());
  REQUIRE(box.set_state("plan", "R1|road|1,2,3|4,5,6"));
  CHECK(box.get_state("plan").value() == "R1|road|1,2,3|4,5,6");
  REQUIRE(box.set_state("plan", "R2"));  // replaced, not appended
  CHECK(box.get_state("plan").value() == "R2");
  CHECK(box.get_state("plan").value() == "R2");  // reading does not consume it
  REQUIRE(box.set_state("plan", ""));            // an empty text clears the slot
  CHECK_FALSE(box.get_state("plan").has_value());

  CHECK_FALSE(box.set_state("", "x"));
  CHECK_FALSE(box.set_state("Bad-Name", "x"));
  CHECK_FALSE(box.set_state("a_name_that_is_far_too_long", "x"));
  for (std::size_t i = 0; i < AutoMailbox::kMaxStateSlots; ++i) {
    REQUIRE(box.set_state("slot" + std::to_string(i), "v"));
  }
  CHECK_FALSE(box.set_state("one_more", "v"));
  CHECK(box.set_state("slot0", "changed"));  // an existing slot can still be written
}
