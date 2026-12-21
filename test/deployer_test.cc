//
// Copyright RIME Developers
// Distributed under the BSD License
//
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>

#include <gtest/gtest.h>

#include <rime/common.h>
#include <rime/config.h>
#include <rime/deployer.h>
#include <rime_api.h>

using namespace rime;

namespace {

// A deployment task that runs a callback with the deployer.
class FunctionTask : public DeploymentTask {
 public:
  explicit FunctionTask(std::function<bool(Deployer*)> fn)
      : fn_(std::move(fn)) {}
  bool Run(Deployer* deployer) override { return fn_(deployer); }

 private:
  std::function<bool(Deployer*)> fn_;
};

an<DeploymentTask> MakeTask(std::function<bool(Deployer*)> fn) {
  return New<FunctionTask>(std::move(fn));
}

using Messages = vector<pair<string, string>>;

// Collects the deployer's messages, which are sent from the work thread.
class MessageLog {
 public:
  explicit MessageLog(Deployer* deployer) {
    deployer->message_sink().connect(
        [this](const string& type, const string& value) {
          std::lock_guard<std::mutex> lock(mutex_);
          messages_.emplace_back(type, value);
        });
  }
  Messages messages() {
    std::lock_guard<std::mutex> lock(mutex_);
    return messages_;
  }

 private:
  std::mutex mutex_;
  Messages messages_;
};

}  // namespace

TEST(RimeDeployerTest, StartWithoutPendingTasksDoesNothing) {
  Deployer deployer;
  EXPECT_FALSE(deployer.StartMaintenance());
  EXPECT_FALSE(deployer.IsWorking());
  EXPECT_FALSE(deployer.IsMaintenanceMode());
  deployer.JoinMaintenanceThread();
}

TEST(RimeDeployerTest, ReportsFailedAndThrowingTasks) {
  Deployer deployer;
  MessageLog log(&deployer);
  vector<int> ran;
  deployer.ScheduleTask(MakeTask([&](Deployer*) {
    ran.push_back(1);
    return false;
  }));
  deployer.ScheduleTask(MakeTask([&](Deployer*) -> bool {
    ran.push_back(2);
    throw std::runtime_error("task failed");
  }));
  deployer.ScheduleTask(MakeTask([&](Deployer*) {
    ran.push_back(3);
    return true;
  }));
  // without threading, the tasks run here and the result is returned
  deployer.StartMaintenance();
  deployer.JoinMaintenanceThread();
  // a failing task does not stop the rest
  EXPECT_EQ((vector<int>{1, 2, 3}), ran);
  EXPECT_EQ((Messages{{"deploy", "start"}, {"deploy", "failure"}}),
            log.messages());
}

#ifndef RIME_NO_THREADING

TEST(RimeDeployerTest, MaintenanceRunsTasksOnWorkThread) {
  Deployer deployer;
  MessageLog log(&deployer);
  std::promise<std::thread::id> started;
  std::promise<void> release;
  auto released = release.get_future().share();
  deployer.ScheduleTask(MakeTask([&](Deployer*) {
    started.set_value(std::this_thread::get_id());
    released.wait();
    return true;
  }));
  ASSERT_TRUE(deployer.StartMaintenance());
  EXPECT_NE(std::this_thread::get_id(), started.get_future().get());
  EXPECT_TRUE(deployer.IsWorking());
  EXPECT_TRUE(deployer.IsMaintenanceMode());
  release.set_value();
  deployer.JoinMaintenanceThread();
  EXPECT_FALSE(deployer.IsWorking());
  EXPECT_FALSE(deployer.IsMaintenanceMode());
  EXPECT_EQ((Messages{{"deploy", "start"}, {"deploy", "success"}}),
            log.messages());
}

TEST(RimeDeployerTest, WorkThreadOutsideMaintenanceMode) {
  Deployer deployer;
  std::promise<void> started;
  std::promise<void> release;
  auto released = release.get_future().share();
  deployer.ScheduleTask(MakeTask([&](Deployer*) {
    started.set_value();
    released.wait();
    return true;
  }));
  ASSERT_TRUE(deployer.StartWork());
  started.get_future().wait();
  EXPECT_TRUE(deployer.IsWorking());
  EXPECT_FALSE(deployer.IsMaintenanceMode());
  release.set_value();
  deployer.JoinWorkThread();
}

TEST(RimeDeployerTest, RunsTasksScheduledWhileWorking) {
  Deployer deployer;
  vector<int> ran;  // written by the work thread only
  std::promise<void> started;
  std::promise<void> release;
  auto released = release.get_future().share();
  deployer.ScheduleTask(MakeTask([&](Deployer*) {
    ran.push_back(1);
    started.set_value();
    released.wait();
    return true;
  }));
  ASSERT_TRUE(deployer.StartMaintenance());
  started.get_future().wait();
  // a second work thread is refused, but its tasks join the running one
  deployer.ScheduleTask(MakeTask([&](Deployer*) {
    ran.push_back(2);
    return true;
  }));
  EXPECT_FALSE(deployer.StartMaintenance());
  deployer.ScheduleTask(MakeTask([&](Deployer*) {
    ran.push_back(3);
    return true;
  }));
  release.set_value();
  deployer.JoinMaintenanceThread();
  EXPECT_EQ((vector<int>{1, 2, 3}), ran);
  EXPECT_FALSE(deployer.HasPendingTasks());
}

TEST(RimeDeployerTest, RunsTasksScheduledWhileReportingSuccess) {
  Deployer deployer;
  MessageLog log(&deployer);
  std::atomic<bool> follow_up_ran{false};
  std::promise<void> reporting;
  std::promise<void> scheduled;
  auto scheduled_future = scheduled.get_future().share();
  bool first_report = true;  // accessed by the work thread only
  deployer.message_sink().connect([&](const string& type, const string& value) {
    if (type == "deploy" && value == "success" && first_report) {
      first_report = false;
      reporting.set_value();
      scheduled_future.wait();
    }
  });
  deployer.ScheduleTask(MakeTask([](Deployer*) { return true; }));
  ASSERT_TRUE(deployer.StartMaintenance());
  // the work thread has emptied its queue and is announcing the result
  reporting.get_future().wait();
  deployer.ScheduleTask(MakeTask([&](Deployer*) {
    follow_up_ran = true;
    return true;
  }));
  scheduled.set_value();
  deployer.JoinMaintenanceThread();
  EXPECT_TRUE(follow_up_ran);
  EXPECT_EQ(
      (Messages{
          {"deploy", "start"}, {"deploy", "success"}, {"deploy", "success"}}),
      log.messages());
}

TEST(RimeDeployerTest, DestructorJoinsWorkThread) {
  std::atomic<bool> finished{false};
  {
    Deployer deployer;
    deployer.user_id = "joined";
    deployer.ScheduleTask(MakeTask([&](Deployer* d) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      // the deployer must still be alive here
      finished = d->user_id == "joined";
      return true;
    }));
    ASSERT_TRUE(deployer.StartWork());
  }
  EXPECT_TRUE(finished);
}

// Frontends keep calling the API while maintenance tasks load the same
// configs on the work thread.
TEST(RimeDeployerTest, ConfigsOpenWhileMaintenanceLoadsThem) {
  Deployer deployer;
  std::promise<void> main_thread_reading;
  auto reading = main_thread_reading.get_future().share();
  std::atomic<bool> done{false};
  std::atomic<int> worker_reads{0};
  deployer.ScheduleTask(MakeTask([&](Deployer*) {
    reading.wait();
    auto* component = Config::Require("config");
    for (int i = 0; i < 200; ++i) {
      the<Config> config(component->Create("config_test"));
      int mineral = 0;
      if (config->GetInt("terrans/tank/cost/mineral", &mineral) &&
          mineral == 150) {
        ++worker_reads;
      }
    }
    done = true;
    return true;
  }));
  ASSERT_TRUE(deployer.StartMaintenance());
  RimeApi* api = rime_get_api();
  int main_reads = 0;
  main_thread_reading.set_value();
  do {
    RimeConfig config = {nullptr};
    if (!api->config_open("config_test", &config)) {
      ADD_FAILURE() << "config_open failed";
      break;
    }
    int mineral = 0;
    if (api->config_get_int(&config, "terrans/tank/cost/mineral", &mineral) &&
        mineral == 150) {
      ++main_reads;
    }
    api->config_close(&config);
  } while (!done);
  deployer.JoinMaintenanceThread();
  EXPECT_EQ(200, worker_reads);
  EXPECT_GT(main_reads, 0);
}

#endif  // RIME_NO_THREADING
