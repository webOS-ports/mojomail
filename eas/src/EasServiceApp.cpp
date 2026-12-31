// @@@LICENSE
//
//      Copyright (c) 2024 Herman van Hazendonk <github.com@herrie.org>
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// LICENSE@@@

#include "EasServiceApp.h"
#include "EasBusDispatcher.h"
#include "EasConfig.h"
#include "data/DatabaseInterface.h"
#include "core/MojLogEngine.h"

#include <cstdio>

// main() lives in EasMain.cpp, which is not part of the
// mojomail-eas-core object library the unit tests link (so they can supply their
// own gtest main). Everything else in this file is in that library.

const char* const EasServiceApp::ServiceName = "com.palm.eas";

EasServiceApp::EasServiceApp()
    : m_dbClient(&m_service)
{
}

EasServiceApp::~EasServiceApp()
{
}

MojErr EasServiceApp::open()
{
    MojErr err;

    // Call superclass open
    err = Base::open();
    MojErrCheck(err);

    // Initialize Luna service
    err = m_service.open(ServiceName);
    MojErrCheck(err);

    err = m_service.attach(m_reactor.impl());
    MojErrCheck(err);

    // Create database interface (real db8 client — see DatabaseInterface.h)
    m_dbInterface.reset(new DatabaseInterface(m_dbClient));

    // Create bus dispatcher
    m_handler.reset(new EasBusDispatcher(m_service, m_dbInterface));

    err = m_handler->open();
    MojErrCheck(err);

    err = m_service.addCategory(MojLunaService::DefaultCategory, m_handler.get());
    MojErrCheck(err);

    fprintf(stderr, "mojomail-eas running!\n");

    return MojErrNone;
}

MojErr EasServiceApp::close()
{
    MojErr err;

    if (m_handler.get()) {
        err = m_handler->close();
        MojErrCheck(err);
        m_handler.reset();
    }

    err = m_service.close();
    MojErrCheck(err);

    err = Base::close();
    MojErrCheck(err);

    return MojErrNone;
}

MojErr EasServiceApp::configure(const MojObject& conf)
{
    MojErr err;

    err = MojServiceApp::configure(conf);
    MojErrCheck(err);

    // The "log" section of the -c config (the levels in the .service file) is
    // applied here: db8's MojApp::configure no longer passes it on to the log
    // engine, so every logger stayed at notice and nothing at info was logged.
    // Only when there is one: a reconfigure without it would reset the levels.
    if (conf.contains(_T("log"))) {
        err = MojLogEngine::instance()->configure(conf, name().data());
        MojErrCheck(err);
    }

    // Parse EAS-specific configuration
    err = EasConfig::GetConfig().ParseConfig(conf);
    MojErrCheck(err);

    return MojErrNone;
}
