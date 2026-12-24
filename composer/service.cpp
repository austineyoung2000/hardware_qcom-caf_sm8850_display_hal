/*
 * Copyright (c) 2019, 2021 The Linux Foundation. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *    * Redistributions of source code must retain the above copyright
 *      notice, this list of conditions and the following disclaimer.
 *    * Redistributions in binary form must reproduce the above
 *      copyright notice, this list of conditions and the following
 *      disclaimer in the documentation and/or other materials provided
 *      with the distribution.
 *    * Neither the name of The Linux Foundation. nor the names of its
 *      contributors may be used to endorse or promote products derived
 *      from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED "AS IS" AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
 * BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE
 * OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
 * IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/*
 * Changes from Qualcomm Innovation Center, Inc. are provided under the following license:
 * Copyright (c) 2022-2024 Qualcomm Innovation Center, Inc. All rights reserved.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#ifdef NX809J_NATIVE_DISPLAY
#include <android/binder_auto_utils.h>
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_stability.h>
#include <android/binder_status.h>
#include <functional>
#endif
#include <hidl/LegacySupport.h>
#include <binder/ProcessState.h>

#include "DisplayConfigAIDL.h"
#include "AidlComposer.h"
#include "QtiComposer3Client.h"
#ifdef COMPOSER3_V3
#include "DisplayAiqeAIDL.h"

using aidl::vendor::qti::hardware::display::aiqe::DisplayAiqeAIDL;
#endif
using aidl::vendor::qti::hardware::display::composer3::AidlComposer;
using aidl::vendor::qti::hardware::display::composer3::QtiComposer3Client;
using aidl::vendor::qti::hardware::display::config::DisplayConfigAIDL;
using android::ProcessState;
using android::sp;
using android::hardware::configureRpcThreadpool;
using android::hardware::joinRpcThreadpool;

#ifdef NX809J_NATIVE_DISPLAY
// Android 17 libc++ headers generate calls to the out-of-line memory hash,
// but NX809J retains the Android 16 vendor libc++. Supply the same algorithm
// locally in the executable; do not replace the common vendor C++ runtime.
// Hash delegation matches LLVM libc++ src/functional.cpp (Apache-2.0 WITH
// LLVM-exception, https://llvm.org/LICENSE.txt).
_LIBCPP_BEGIN_NAMESPACE_STD
[[__gnu__::__pure__]] _LIBCPP_EXPORTED_FROM_ABI
size_t __hash_memory(_LIBCPP_NOESCAPE const void* ptr, size_t size) _NOEXCEPT {
  return __murmur2_or_cityhash<size_t>()(ptr, size);
}
_LIBCPP_END_NAMESPACE_STD

// Wire-compatible implementation of the five transactions exported by the
// stock Android 16 NX809J IZteDisplay V1 library. The existing vendor VINTF
// fragment and SELinux service label are retained; no new interface library
// or compatibility declaration is installed.
extern "C" int32_t nx809j_ztedisp_dispatch(int32_t transaction, int32_t display, int32_t value);

namespace {
constexpr char kZteDescriptor[] = "vendor.qti.hardware.display.ztedisp.IZteDisplay";
constexpr char kZteInstance[] = "vendor.qti.hardware.display.ztedisp.IZteDisplay/default";
constexpr char kZteHash[] = "6b36f37b086e422936710fe9e1d12be13e953976";
constexpr transaction_code_t kZteVersionTransaction = 16777215;
constexpr transaction_code_t kZteHashTransaction = 16777214;

void *ZteOnCreate(void *args) { return args; }
void ZteOnDestroy(void *) {}

binder_status_t WriteZteStatus(AParcel *out, int32_t result) {
  ndk::ScopedAStatus status(result == 0
                               ? ndk::ScopedAStatus::ok()
                               : ndk::ScopedAStatus::fromServiceSpecificError(result));
  return AParcel_writeStatusHeader(out, status.get());
}

binder_status_t ZteOnTransact(AIBinder *, transaction_code_t code, const AParcel *in,
                              AParcel *out) {
  if (code == kZteVersionTransaction || code == kZteHashTransaction) {
    binder_status_t status = WriteZteStatus(out, 0);
    if (status != STATUS_OK) return status;
    if (code == kZteVersionTransaction) return AParcel_writeInt32(out, 1);
    return AParcel_writeString(out, kZteHash, sizeof(kZteHash) - 1);
  }
  if (code < 1 || code > 5) return STATUS_UNKNOWN_TRANSACTION;

  int32_t display = 0;
  int32_t value = 0;
  binder_status_t status = AParcel_readInt32(in, &display);
  if (status != STATUS_OK) return status;

  // 1 enablePanelDim(int, bool); 2 updateAodBacklight(int, int);
  // 3 updateAcl(int, int); 4 gameLimit(int, int); 5 updateDigdim(int, bool).
  if (code == 1 || code == 5) {
    bool enable = false;
    status = AParcel_readBool(in, &enable);
    value = enable ? 1 : 0;
  } else {
    status = AParcel_readInt32(in, &value);
  }
  if (status != STATUS_OK) return status;

  return WriteZteStatus(out, nx809j_ztedisp_dispatch(static_cast<int32_t>(code), display, value));
}

ndk::SpAIBinder RegisterZteDisplay() {
  static AIBinder_Class *clazz =
      AIBinder_Class_define(kZteDescriptor, ZteOnCreate, ZteOnDestroy, ZteOnTransact);
  if (!clazz) {
    ALOGE("NX809J: could not define ZTE display Binder class");
    return ndk::SpAIBinder();
  }
  ndk::SpAIBinder binder(AIBinder_new(clazz, nullptr));
  if (!binder.get()) {
    ALOGE("NX809J: could not create ZTE display Binder");
    return binder;
  }
  AIBinder_markVintfStability(binder.get());
  binder_status_t status = AServiceManager_addService(binder.get(), kZteInstance);
  if (status != STATUS_OK) {
    ALOGE("NX809J: ZTE display registration failed (%d)", status);
  } else {
    ALOGI("NX809J: registered stock-compatible ZTE display V1");
  }
  return binder;
}
}  // namespace
#endif

int main(int, char **) {
  ALOGI("Creating Display HW Composer HAL");

  // TODO(user): double-check for SCHED_FIFO logic
  // the conventional HAL might start binder services
  ProcessState::initWithDriver("/dev/vndbinder");
  sp<ProcessState> ps(ProcessState::self());

  // Explicitly set thread priority in case it isn't inherited correctly
  setpriority(PRIO_PROCESS, 0, sdm::kThreadPriorityUrgent);

  // same as SF main thread
  struct sched_param param = {0};
  param.sched_priority = 2;
  if (sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &param) != 0) {
    ALOGE("Couldn't set SCHED_FIFO: %d", errno);
  } else {
    ALOGI("Scheduler priority settings completed");
  }

  ALOGI("Configuring RPC threadpool");
  configureRpcThreadpool(4, true /*callerWillJoin*/);
  ALOGI("Configuring RPC threadpool...done!");

  ALOGI("Registering AidlComposer as a service");
  ABinderProcess_setThreadPoolMaxThreadCount(0);
  ALOGI("Creating AidlComposer extensions(QtiComposer3Client) service");
  std::shared_ptr<QtiComposer3Client> qticomposer = ndk::SharedRefBase::make<QtiComposer3Client>();
  std::shared_ptr<AidlComposer> composer = ndk::SharedRefBase::make<AidlComposer>(qticomposer);
  const std::string instance = std::string() + AidlComposer::descriptor + "/default";
  if (!composer->asBinder().get()) {
    ALOGW("AidlComposer's binder is null");
  }

  ndk::SpAIBinder composerBinder = composer->asBinder();
  ALOGI("Registering QtiComposer3Client as an AidlComposer extension service");
  binder_status_t status =
      AIBinder_setExtension(composerBinder.get(), qticomposer->asBinder().get());
  if (status != STATUS_OK) {
    ALOGW("Failed to register QtiComposer3Client as an AidlComposer extension service (status:%d)",
          status);
  } else {
    ALOGI("Successfully registered QtiComposer3Client as an AidlComposer extension service");
  }

  status = AServiceManager_addService(composerBinder.get(), instance.c_str());
  if (status != STATUS_OK) {
    ALOGW("Failed to register AidlComposer as a service (status:%d)", status);
  } else {
    ALOGI("Successfully registered AidlComposer as a service");
  }

  ALOGI("Registering DisplayConfig AIDL as a service");
  std::shared_ptr<DisplayConfigAIDL> displayConfig = ndk::SharedRefBase::make<DisplayConfigAIDL>();
  const std::string instance2 = std::string() + DisplayConfigAIDL::descriptor + "/default";
  if (!displayConfig->asBinder().get()) {
    ALOGW("Display Config AIDL's binder is null");
  }

  status = AServiceManager_addService(displayConfig->asBinder().get(), instance2.c_str());
  if (status != STATUS_OK) {
    ALOGW("Failed to register DisplayConfig AIDL as a service (status:%d)", status);
  } else {
    ALOGI("Successfully registered DisplayConfig AIDL as a service");
  }

#ifdef COMPOSER3_V3
  std::shared_ptr<DisplayAiqeAIDL> displayAiqe = ndk::SharedRefBase::make<DisplayAiqeAIDL>();
  if (displayAiqe->isSupported()) {
    ALOGI("Registering DisplayAiqe AIDL as a service");
    const std::string instance3 = std::string() + DisplayAiqeAIDL::descriptor + "/default";
    if (!displayAiqe->asBinder().get()) {
      ALOGW("DisplayAiqe AIDL's binder is null");
    }

    status = AServiceManager_addService(displayAiqe->asBinder().get(), instance3.c_str());
    if (status != STATUS_OK) {
      ALOGW("Failed to register DisplayAiqe AIDL as a service (status:%d)", status);
    } else {
      ALOGI("Successfully registered DisplayAiqe AIDL as a service");
    }
  }
#endif

#ifdef NX809J_NATIVE_DISPLAY
  // Keep the Binder reference alive while the composer service runs.
  ndk::SpAIBinder zteDisplay = RegisterZteDisplay();
#endif

  ps->setThreadPoolMaxThreadCount(4);
  ps->startThreadPool();
  ALOGI("ProcessState initialization completed");

  ALOGI("Joining RPC threadpool...");
  ABinderProcess_setThreadPoolMaxThreadCount(5);
  ABinderProcess_startThreadPool();
  ABinderProcess_joinThreadPool();

  return 0;
}
