#include "app/process_signals.hpp"

#include <gtest/gtest.h>

TEST(ProcessSignalsTest, RequestStopSetsFlagAndResetClearsIt) {
  sentinel::app::reset_stop_request();
  EXPECT_FALSE(sentinel::app::stop_requested());
  sentinel::app::request_stop();
  EXPECT_TRUE(sentinel::app::stop_requested());
  sentinel::app::reset_stop_request();
  EXPECT_FALSE(sentinel::app::stop_requested());
}

TEST(ProcessSignalsTest, InstallHandlersClearsPreviousStopFlag) {
  sentinel::app::request_stop();
  EXPECT_TRUE(sentinel::app::stop_requested());
  sentinel::app::install_stop_handlers();
  EXPECT_FALSE(sentinel::app::stop_requested());
  sentinel::app::reset_stop_request();
}
