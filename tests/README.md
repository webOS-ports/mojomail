mojomail test and hardening harness
===================================

Three layers: the unit tests of email-common and the three services, the
sanitizers and valgrind over them, and static analysis and a warning gate
over the sources.

mojomail is five CMake projects (`common/`, `imap/`, `pop/`, `smtp/`, `eas/`),
each built by its own recipe. Every script here takes a Yocto recipe workdir
(`tmp/work/<arch>/mojomail-imap/<ver>`) for the toolchain and the sysroot:
mojomail-imap's sysroot has what all five need, googletest included. They
build email-common first and the services against it
(`-DEMAILCOMMON_BUILD_DIR`), so a change to email-common is tested in the
services too, not against the email-common installed in the sysroot.

Unit tests (`*/test/`)
----------------------

The gtest suites from the original Palm tree, which had not been built
since Palm's own desktop build (the `gtest.sh` runners that pointed at
`/opt/Palm/...` are gone), revived and extended. Each component has an
`option(BUILD_TESTING ...)`, off by default, that adds its `test/`
directory:

| Binary | What it covers |
|---|---|
| `email-common-tests` | activities and activity sets, network status, the command manager and its priority queue, email/MIME parsing and writing, RFC 2047, preview text, the stream filters (base64, quoted-printable, UTF-8, deflate/inflate, line reader), string utilities, the folder adapter, curl |
| `mojomail-imap-tests` | the IMAP response parsers, the request manager, UID maps, folder list diffs, special-folder picking, the sync engine, local-change sync, the login errors, the IDLE refresh limit |
| `mojomail-pop-tests` | the old-emails cache |
| `mojomail-smtp-tests` | CRLF termination, account validation |
| `mojomail-eas-tests` | the command slot-leak fix (a failed EAS command releases its CommandManager slot, and Complete() is idempotent); what the calendar, contact and task adapters upload; the Sync command against a fake database and server, both ways; the queries DatabaseInterface sends to db8; EasClient's state machine, command queue, account record and lifecycle (`eas/test/client/`), with its commands answered by the test and the bus by `FakeBus`; every bus method of EasBusDispatcher (`eas/test/dispatcher/`): what it starts, what it answers, and what it does with a payload that is malformed |

The services' tests are linked from the service's own objects (the
`mojomail-<service>-core` object library, everything but `main()`), with the
mocks in `common/test-shared/`.

The Sync tests of mojomail-eas (`eas/test/commands/SyncCommand*Test.cpp`) run
the real `SyncCommand` between two stand-ins:

- the server: `EasNetworkCommand::SendRequest(body, contentType)`, the one
  place a POST leaves for curl, is virtual, and `TestSyncCommand` keeps the
  request instead. The test reads its WBXML and answers through
  `HandleHttpResponse()` with a reply written by `SyncReply`
  (`SyncTestSupport.h`);
- db8: `FakeEasDatabase` (`eas/test/data/`), an in-memory `DatabaseInterface`.
  A call is queued and answered later from `Pump()`, with the slot still
  connected while its handler runs, as under `MojServiceRequest`; a slot
  connected twice fails the test. It models `_rev`, deleted rows, the kinds'
  revSets, paging and the order of an index that includes deleted rows.
  `FakeEasDatabaseTest` pins that, and compares the revSets with the kind
  files in `eas/files/db8/kinds/`.

`SyncFixture::Sync(key, server, slowDatabase)` runs one command to its end;
with `slowDatabase` every reply of the server arrives before the database has
answered what the reply before it queued. `DatabaseInterfaceTest` runs the
real `DatabaseInterface` on a `MojDbServiceClient` whose service records the
payloads (`RecordingDbService`), so the queries the fake answers are checked
as db8 would get them.

`EasClient` (`eas/test/client/`) runs as `TestEasClient`: the commands its
state machine makes (Options, Provision, FolderSync, Sync, Ping) come from
virtual `Create*Command()` functions, and the test's versions keep their
request and are answered by the test; what the client sends to other
services goes to `FakeBus`. `ClientFixture` has the server's side of the
handshake a step at a time. The client's clock and the timer of its Ping
retries are the test's too (`now`, `retries`, `PingRetryDue()`), so a wait of
minutes takes no time. `EasClientWirePingTest` is the exception: its Pings
are real `PingCommand`s that go through curl on a worker thread to
`LoopbackServer`, which holds them the way a server holds a Ping, so that
stopping one on the wire is tested where it happens (and under TSan).

`EasBusDispatcher` (`eas/test/dispatcher/`) is called the way the service
calls it, `CategoryHandler::invoke()` with the method's name and a payload,
with `FakeMessage` as the caller's message. Its service is `FakeLunaService`,
a `MojLunaService` without a bus that keeps the requests made with
`createRequest()` for the test to answer, and its clients are
`TestEasClient`s (`CreateClient()` is virtual). The validateAccount probe,
which the dispatcher runs with curl on the calling thread, and the attachment
Fetch, whose transfers run on a worker thread, talk to `LoopbackServer`, an
HTTP server on 127.0.0.1 inside the test; it can keep an answer back
(`AnswerOnRelease()`), so that a test sees a download between two of its
ranges. Attachments are written under a directory of the test's
(`AttachmentRoot()` is virtual).

A client that is taken out of service (`EasClientStopTest.cpp`: `Shutdown()`
for a deleted account or a closing service, `Disable()`/`Enable()` for
accountEnabled) is checked for what it stops, what it fails and what no
longer moves it. That the dispatcher keeps a removed client until its
commands are back is counted in live clients (`TestEasClient::Live()`), and
`EasDispatcherWireTest` deletes an account and closes the service with a real
Ping held on the wire, which under ASan and TSan is where a client freed too
early shows.

Not driven by any test: SendMail, MoveEmail, DeleteEmail, MeetingResponse and
GalSearch beyond being queued by their bus methods; exchangeCode's token
request and validateAccount for an account without a server (both go to
Microsoft's servers); the curl transfer on the worker threads for any
command but Ping and the attachment Fetch; and the message body `SyncCommand` writes to a file under
`/var/lib/mojomail-eas`.

Tests that pin a fixed bug:

- `ActivitySetTest.TestEnd`, `TestEndActivityHeldOnlyBySet`: ending an
  activity the set holds the last reference to (the use-after-free that
  crashed mojomail-imap during sync)
- `CommandManagerTest.TestCompletedCommandKeptUntilCleanup`: a completed
  command stays alive until the idle cleanup, not freed inside its own
  completion
- `CommandManagerTest.TestAbortPendingKeepsOrder`: removing a pending command
  keeps the priority queue a heap
- `IdleLimitTrackerTest.*`: learning a server's idle drop (TransIP's 30 s)
  and re-issuing IDLE inside it
- `AsyncEmailWriterTest.TestSymlinkPartRefused`, `TestFifoPartRefused`: an
  attachment path that is a symlink or not a regular file is refused, and a
  FIFO no longer blocks the writer in open()
- `DeflateInflateTest`: the deflater's default window, which zlib 1.2.9 and
  later refused
- `UIDMapTest.TestDuplicatesRemoved`: a UID the server lists twice is kept
  once
- `Rfc2047DecoderTest.TestNoEncodingSeparator`: "=?=" is refused on 64-bit
  targets as on 32-bit ones
- `GIOChannelWrapperTest.TestIsClosedAfterShutdown`: the wrapper no longer
  hides AsyncIOChannel's state behind members of the same name
- `SmtpValidatorTest.TestLoginFailureRepliesBeforeQuit`: a rejected login
  is answered before QUIT, which can end the validator when the server has
  already closed the connection (the crash on a wrong Gmail app password)
- `LoginCommandTest.*`: a login the server refuses for now ("NO
  [UNAVAILABLE] Account is temporarily unavailable.") is not taken for a bad
  password, which stopped the account from syncing until a login succeeded
- `NetworkStatusTest.*`: Wi-Fi whose online check failed ("onInternet":
  "no") is not picked to carry push, so IMAP is no longer bound to an
  address that leads nowhere while cellular is online; webOS OSE's cellular
  ("wan" with "connected" and its data context's address) counts as
  connected and carries push once Wi-Fi is gone
- `NetworkStatusMonitorTest.*`: the status follows the connection manager's
  getStatus subscription, so Wi-Fi going is seen (through the activity alone
  the status stayed as it was when the activity started, and IMAP kept
  binding to the gone Wi-Fi address: EADDRNOTAVAIL); an activity's older
  status does not override it; without the subscription the activity's
  status is used
- `EasCommandFailureTest.*`: a failed EAS command is handed back to the
  CommandManager (`Failure()` calls `Complete()`), so its active slot is
  freed instead of leaking; ten failures free all ten slots; and `Complete()`
  is idempotent (the `m_completed` guard), so a subclass that calls it after
  `Failure()` does not double-release. Without the fix the manager's ten
  active slots leaked over a long session and the client wedged in
  State_Syncing, stranding searchGal/sendMail
- `SyncUploadTest.FailedGatherLeavesTheChangesForTheNextSync`,
  `GatherFailingHalfWayUploadsNothing`,
  `FailedContainerLookupLeavesTheChangesForTheNextSync`: a Sync that could
  not read the local changes leaves the folder's upload watermark alone.
  It used to move it to the highest revision anyway, and the changes it had
  not read were never uploaded
- `EasClientSyncTest.SyncAccountOnAColdClientLoadsTheAccountThenSyncs`,
  `SyncAccountDuringTheHandshakeRunsAfterIt`: a syncAccount that reaches a
  client without its account (the first one after the service starts) is
  kept and run once the account is there. It used to be dropped
- `EasClientSyncTest.SyncFolderOnAColdClientLoadsTheAccountThenSyncsThatFolder`,
  `ARememberedSyncFolderKeepsItsResetFlag`,
  `SyncFolderDuringTheHandshakeRunsAfterIt`: the same for a syncFolder,
  with its reset flag; and `SyncAccountOnAnIdleClientWithoutFoldersReadsThemFirst`,
  `SyncFolderOnAnIdleClientWithoutFoldersReadsThemFirst`: a client that
  another request made (a sendMail) is idle without having read its
  folders, and a sync found none to sync
- `EasClientStateTest.TheNextSyncAccountRetriesAFailedOptions`,
  `TheNextSyncAccountRetriesAFailedProvision`,
  `TheNextSyncFolderRetriesAFailedFolderSync`: a failed step of the
  handshake leaves the client needing that step, and the next request sends
  it again. The client used to wait in the step's state until a new seed
- `EasClientStateTest.ARefusedFolderSyncKeyIsRetriedFromZero`,
  `ASecondRefusedFolderSyncKeyFailsTheCommand`: FolderSync status 9 is
  answered with one request from key 0. The command used to reset its key
  and then neither send nor end
- `EasClientPingTest.ChangesOnTheServerAreSynced`,
  `AQuietHeartbeatIsFollowedByTheNextPing`: push. Both steps were commented
  out, so a change was noticed and never fetched, and push ended after the
  first heartbeat. The id of a changed folder is also read where a server
  puts it, as the text of `<Folder>`
- `EasClientPingTest.ACommandThatIsQueuedCancelsThePing`,
  `ASyncAccountDuringAPingSyncsAndPushGoesOn`,
  `EasClientWirePingTest.StopPingEndsTheTransferOnTheWire`: a Ping makes way
  for any other command and is taken off the wire. Cancelling was a flag
  nothing looked at, a syncAccount during a Ping was ignored, and a Ping
  that was stopped never completed
- `EasClientPingTest.ThePingsTransferMayTakeAsLongAsTheHeartbeat`: the
  transfer of a Ping had the 30 seconds of every other command
- `EasClientPingTest.AFailedPingIsFollowedByTheNextOnlyAfterAWait`,
  `AfterFiveRefusalsPushStopsWithAnAccountError`,
  `AServerThatAnswersAtOnceIsNotAskedInALoop`,
  `APingCanAskForAFolderSync`: a Ping that fails, or that asks for a
  FolderSync, no longer stays "active" with nothing on the wire, and the
  next one waits (30 s, doubling to 8 min) instead of following at once
- `EasClientPingTest.AHeartbeatRefusedTwiceFailsThePing`,
  `EachKindOfRefusalFailsThePing` (under UBSan): status 5 is answered once
  with the server's interval, and a status that is no `PingStatus` is not
  loaded as one
- `EasClientSeedTest.ASecondSeedBeforeTheFirstIsAnsweredReplacesIt`,
  `FoldersAskedForTwiceAreLoadedOnce`,
  `EasClientCredentialsTest.ASecondReadReplacesTheFirst`,
  `EasClientCapabilitiesTest.ASecondChangeReplacesTheOneStillOut`,
  `EasClientPurgeTest.APurgeAskedForTwiceStartsOverCleanly`: a slot is
  cancelled before it goes on a second request (two token refreshes close
  together connected one slot to two requests)
- `EasClientCredentialsTest.WithoutATokenTheAccountIsInError`,
  `EasDispatcherAccountTest.AFieldOfTheWrongTypeIsNotThere`,
  `AccountUpdatedWithoutATokenAsksTheAccountsService`: a token that is
  null, a number or an object is no token. db8 gives such a value as its
  text, and "null" replaced the stored token
- `EasClientStateTest.AnAccountWithoutARecordStartsBlankAndStopsAtOptions`:
  an account with no server fails with "No server URL configured" instead
  of asking the host "Microsoft-Server-ActiveSync"
- `EasDispatcherTest.AnAccountIdThatIsNotAStringIsMissing`: an accountId
  that is null, a number, an object or "" is refused; each used to make a
  client that stayed until the service stopped
- `EasDispatcherBridgeTest.ARequestThatCannotBeSentFailsTheCallAndFreesTheNext`:
  a createBridgeAccount whose request to the Accounts service could not be
  sent is answered with the error; it used to stay "in progress" and
  refuse every later one
- `EasDispatcherAttachmentTest.*` (under UBSan): the base64 decoder of the
  attachment Fetch no longer overflows a signed int from the sixth symbol on
- `EasDispatcherAttachmentTest.AnAttachmentLargerThanARangeIsFetchedARangeAtATime`,
  `TheBytesOfAMultipartAnswerAreTakenAsTheyAre`,
  `TheFileHasItsNameOnlyWhenItIsComplete`,
  `TheServiceGoesOnWhileARangeIsOnItsWay`: an attachment is fetched a range
  (1 MiB) at a time, as the bytes themselves (`MS-ASAcceptMultiPart`), on a
  worker thread. It used to be asked for whole, as base64 in one answer, on
  the service's own thread: Exchange Online refuses that for an attachment of
  about 8 MB or more (Fetch status 11), and the app showed "Unable to
  download attachment"
- `EasClientScheduleTest.AnAccountOnAnIntervalIsSyncedByAnActivity`,
  `AManualAccountNeitherPushesNorIsScheduled`,
  `TheScheduledSyncsActivityIsGivenBackToComeAgain`,
  `EasDispatcherSyncTest.AScheduledSyncAccountSyncsAndGivesItsActivityBack`:
  the sync frequency of the account record is gone by. Nothing synced an
  account on its interval (only the token refresh did, about once an hour),
  and the values were not the ones the email app writes: its push (-1) was
  taken for "not push" and its manual (0) for push
- `EasClientScheduleTest.TheSettingsOfTheRecordAreWatched`,
  `ASettingFromAnIntervalToPushStartsPushAndEndsTheSchedule`,
  `ASettingFromPushToAnIntervalEndsPushAndSchedules`,
  `AChangedSyncWindowSyncsTheAccount`,
  `EasDispatcherSyncTest.AccountPreferencesChangedReadsTheSettingsAndGoesByThem`:
  a setting changed in the email app's Account Settings takes effect when it
  is written; the service used to see it at the next token refresh at best
- `EasClientScheduleTest.ASaveKeepsWhatAccountSettingsWrote`,
  `DatabaseInterfaceTest.AnAccountThatHasItsRecordIsMergedIntoIt`,
  `EasClientSaveTest.EverySaveAfterTheFirstUpdatesTheSameRecord`: the
  account record is merged into, and the sync settings are written only when
  it is created. It was put whole with the fields the service knows, which
  wiped the app's settings (signature, notifications) at every save and
  failed on the record's `_rev` once the app had written to it
- `EasServiceAppTest.TheLogLevelsOfTheServiceFileAreApplied`: mojomail-eas
  applies the log levels of its service file, as the other three do. It
  logged at notice, so a sync left no line in the journal
- `EasClientScheduleTest.AClientTakenDownWaitsForNoAnswerOfTheActivityManager`:
  a client that is shut down lets go of its requests to the activity manager

Fixed without a test, as nothing here can drive them yet (there is no SMTP
or IMAP session mock): SMTP's RCPT TO reply codes, the SMTP reply fields
read before the first reply, SmtpAccountEnableCommand's bus reply when its
first step throws, and ImapSyncSessionCommand skipping its parent's
Cleanup().

Build and run them on the host (the corei7-64 build runs against its
sysroot):

    cmake -S common -B build/common -DBUILD_TESTING=ON ...   # recipe's toolchain.cmake
    cmake -S imap -B build/imap -DBUILD_TESTING=ON -DEMAILCOMMON_BUILD_DIR=$PWD/build/common ...
    <sysroot>/usr/lib/ld-linux-x86-64.so.2 --library-path build/common:<sysroot>/usr/lib \
        build/imap/test/mojomail-imap-tests

The tests need no bus, database or network; `AsyncEmailWriterTest` writes
its part files under `/tmp`, where the writer's sandbox check lets them be.
On a device, copy the armv7 or aarch64 binaries (gtest is linked
statically) and the matching `libemail-common.so.2`.

Hardening (`hardening/`)
------------------------

- `run-sanitizers.sh <corei7-64 workdir>`: all five suites under ASan+UBSan
  (with LeakSanitizer) and TSan, each built with gcc and with clang, and
  under valgrind memcheck on the image toolchain's own build. clang also
  gets its integer and nullability checks, with boost's headers left out
  (`sanitizer-ignorelist.txt`). TSan leaves out what glib does to its own
  memory across threads (`tsan-suppressions.txt`): glib is not instrumented
  and its locks are invisible to the sanitizer. The image toolchain ships no sanitizer
  runtimes, so the host's gcc and clang build against the sysroot
  (`host-sysroot.cmake`); the host's glibc is the sysroot's.
- `static-analysis.sh <corei7-64 workdir>`: gcc `-fanalyzer` at -O0 and -O2,
  the clang analyzer with the alpha checkers, clang-tidy, cppcheck
  (exhaustive, inconclusive), flawfinder and Coccinelle (`cocci/`), over
  `*/src`. It fails on any finding not in `baseline.txt`, where each entry
  that was looked at and left has its reason. cppcheck's style notes are
  listed but do not gate. sparse is not run: it parses C only.
  gcc's analyzer runs at its default budget. Where it gives up on a path it
  says so; those notes go to `analyzer-coverage.txt` and do not gate,
  because which files they hit changes from run to run. A file any tool has
  not finished within `MOJ_ANALYSIS_TIMEOUT` seconds (600) is a gating
  finding. A run took about four minutes with 64 parallel jobs, and two
  runs gave the same findings.
- `build-all.py <workdir>...`: the warning gate. All five components and
  their tests, for each architecture given, with the image's gcc and with
  the host's clang, at `-Wall -Wextra` and with assertions on. A warning in
  mojomail's own files that is not in `warnings-baseline.txt` fails it. Run
  it with the armv7, aarch64 and corei7-64 workdirs.
- `mutation-check.py <corei7-64 workdir>`: shows the tests can fail. Each
  mutant puts back one of the bugs above, or breaks a behaviour a revived
  legacy suite pins, and has to be caught by a test, by ASan, or by a
  timeout. The tree as it is has to build and pass in all five components
  first, and again at the end. A mutant in between is built and run only
  where it can show: one in `common/` everywhere, one in a service in that
  service.

The Coccinelle rule `ref-then-erase.cocci` looks for the bug class behind
the sync crash: a reference to a container element used after `erase()`.
It is checked against `cocci/selftest.cpp`, so a rule that silently matches
nothing fails the gate instead of passing it.

Clang and db8
-------------

db8's `MojOsLinuxInternal.h` defines `MojAtomicCAS()` only for GCC 4.4 and
later and `#error`s otherwise; clang reports itself as GCC 4.2. Claiming a
later GCC (`-fgnuc-version=`) breaks glibc's fortified headers instead, so
the clang builds here put a copy of that one header, made from the
sysroot's on every run with clang accepted next to GCC, ahead of it on the
quoted-include path (`moj_clang_db8_shim` in `lib.sh`). The fix belongs in
db8; once it is there the shim can go.
