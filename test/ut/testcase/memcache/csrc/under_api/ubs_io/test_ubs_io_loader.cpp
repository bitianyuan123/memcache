/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.
 * MemCache_Hybrid is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

#include <dlfcn.h>
#include <gtest/gtest.h>
#include "dl_ubsio_api.h"

namespace ock::mmc {
Result LoadWithMissingSymbol(Result (*load)(), void *handle, const char *symbol);

TEST(UbsIoLoaderTest, MissingInitInfoSymbolRejectsLibrary)
{
    DlUbsioApi::CleanupLibrary();
    void *handle = dlopen("libubsio_kvc.so.1", RTLD_NOW | RTLD_LOCAL);
    ASSERT_NE(handle, nullptr) << dlerror();
    EXPECT_EQ(LoadWithMissingSymbol(DlUbsioApi::LoadLibrary, handle, "UbsioGetInitInfo"), MMC_ERROR);
    UbsioInitInfo info{UBSIO_UNDERFS_BUTT, 0, 0};
    EXPECT_EQ(DlUbsioApi::UbsioGetInitInfo(info), MMC_NOT_INITIALIZED);
    EXPECT_EQ(info.underFsType, UBSIO_UNDERFS_BUTT);

    EXPECT_EQ(DlUbsioApi::LoadLibrary(), MMC_OK);
    DlUbsioApi::CleanupLibrary();
    EXPECT_EQ(dlclose(handle), 0);
}
} // namespace ock::mmc
