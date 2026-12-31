#!/usr/bin/env python3
# Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
#
# SPDX-License-Identifier: Apache-2.0
#
# mutation-check.py [--work DIR] <corei7-64 recipe workdir>
#
# Shows the tests can fail: each mutant below breaks one behaviour they are
# meant to pin, in a copy of the tree, and the ASan+UBSan build (host gcc on
# the recipe's sysroot, as run-sanitizers.sh builds it) has to fail on it -
# through a test, through ASan, or by hanging past the timeout. The
# unmutated copy has to pass first, or nothing below means anything.
#
# One copy and one build serve all mutants: each is applied, built
# incrementally, run, and taken out again.
#
# The unmutated copy is built and run whole. A mutant is then built and run
# only where it can show: one in email-common in all five components, since
# the services are built against it, one in a service in that service alone
# (no component uses another service's sources). What the mutant before it
# changed is rebuilt along with it, so no build ever holds an old mutant.

import argparse, os, shutil, subprocess, sys

ap = argparse.ArgumentParser()
ap.add_argument("--work", default=os.path.expanduser("~/claude-scratch/mojomail/mutants"))
ap.add_argument("workdir")
opts = ap.parse_args()
# A line for each mutant as it is done, also into a log file
sys.stdout.reconfigure(line_buffering=True)

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.abspath(os.path.join(HERE, "..", ".."))
COMPONENTS = ("common", "imap", "pop", "smtp", "eas")
BINARY = {"common": "test/email-common-tests", "imap": "test/mojomail-imap-tests",
          "pop": "test/mojomail-pop-tests", "smtp": "test/mojomail-smtp-tests",
          "eas": "test/mojomail-eas-tests"}

AS = "common/src/activity/ActivitySet.cpp"
CM = "common/src/client/CommandManager.cpp"
CMH = "common/include/public/email-common/client/CommandManager.h"
AEW = "common/src/email/AsyncEmailWriter.cpp"
SC = "eas/src/commands/SyncCommand.cpp"
EC = "eas/src/EasClient.cpp"
ED = "eas/src/EasBusDispatcher.cpp"
FS = "eas/src/commands/FolderSyncCommand.cpp"
PC = "eas/src/commands/PingCommand.cpp"
PCH = "eas/inc/commands/PingCommand.h"
ECM = "eas/src/commands/EasCommand.cpp"
DBI = "eas/src/data/DatabaseInterface.cpp"
EAH = "eas/inc/data/EasAccount.h"

# name, file, text, replacement, what should catch it
MUTANTS = [
    # The use-after-free that crashed mojomail-imap on the phone
    ("activity-ref-then-erase", AS,
     "const ActivityPtr activity = *it;", "const ActivityPtr& activity = *it;",
     "AddressSanitizer: heap-use-after-free"),
    ("active-command-ref-then-erase", CM,
     "\t\t\tfound = true;\n\t\t\t// Take a copy: erase() shifts the next command into this slot.\n"
     "\t\t\tconst CommandPtr completed = *it;",
     "\t\t\tfound = true;\n\t\t\t// Take a copy: erase() shifts the next command into this slot.\n"
     "\t\t\tconst CommandPtr& completed = *it;",
     "CommandManagerTest.TestCompletedCommandKeptUntilCleanup"),
    ("pending-queue-not-reheaped", CMH,
     "c.erase(it); std::make_heap(c.begin(), c.end(), comp);", "c.erase(it);",
     "CommandManagerTest.TestAbortPendingKeepsOrder"),
    # The IDLE refresh learns the shortest drop, never a longer one
    ("idle-limit-takes-longer-drop", "imap/inc/client/IdleLimitTracker.h",
     "int limit = std::min(seconds, m_lastShortDrop);", "int limit = std::max(seconds, m_lastShortDrop);",
     "IdleLimitTrackerTest"),
    # A login refused for now is not a bad password
    ("login-unavailable-is-bad-password", "imap/src/commands/LoginCommand.cpp",
     'boost::istarts_with(line, "[UNAVAILABLE]")', "false",
     "LoginCommandTest.UnavailableIsNotABadPassword"),
    ("login-inuse-is-bad-password", "imap/src/commands/LoginCommand.cpp",
     'boost::istarts_with(line, "[INUSE]")', "false",
     "LoginCommandTest.InUseIsNotABadPassword"),
    ("login-limit-is-bad-password", "imap/src/commands/LoginCommand.cpp",
     'boost::istarts_with(line, "[LIMIT]")', "false",
     "LoginCommandTest.LimitIsNotABadPassword"),
    ("login-serverbug-is-bad-password", "imap/src/commands/LoginCommand.cpp",
     'boost::istarts_with(line, "[SERVERBUG]")', "false",
     "LoginCommandTest.ServerBugIsNotABadPassword"),
    ("login-refusal-never-bad-password", "imap/src/commands/LoginCommand.cpp",
     "return MailError::BAD_USERNAME_OR_PASSWORD;", "return MailError::ACCOUNT_UNAVAILABLE;",
     "LoginCommandTest.AuthenticationFailedIsABadPassword"),
    # Attachment parts: what the writer must refuse, and must not hang on
    ("part-follows-symlinks", AEW,
     "O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK", "O_RDONLY | O_CLOEXEC | O_NONBLOCK",
     "AsyncEmailWriterTest.TestSymlinkPartRefused"),
    ("part-open-blocks-on-fifo", AEW,
     "O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK", "O_RDONLY | O_NOFOLLOW | O_CLOEXEC",
     "timeout"),
    ("part-not-regular-accepted", AEW,
     "if(!S_ISREG(st.st_mode)) {", "if(false) {",
     "AsyncEmailWriterTest.TestFifoPartRefused"),
    # zlib refuses a raw-deflate window of 2^8
    ("deflate-window-256", "common/include/public/email-common/stream/DeflaterOutputStream.h",
     "int windowBits = -9,", "int windowBits = -8,",
     "DeflateInflateTest.TestDeflateInflate"),
    # Legacy suites, revived: each still pins what it was written for
    ("qp-soft-line-break-kept", "common/src/stream/QuotePrintableDecoderOutputStream.cpp",
     "if (m_hi=='\\r' && lo=='\\n')", "if (false && m_hi=='\\r' && lo=='\\n')",
     "QuotePrintableDecoderOutputStreamTest"),
    ("uidvalidity-overflow-not-truncated", "imap/src/protocol/ExamineResponseParser.cpp",
     "m_uidValidity = (UID) uidValidity;",
     "m_uidValidity = uidValidity > MojUInt32Max ? 0 : (UID) uidValidity;",
     "ExamineResponseParserTest.TestUIDValidityOverflow"),
    ("uidmap-keeps-duplicates", "imap/src/sync/UIDMap.cpp",
     "m_uids.erase(std::unique(m_uids.begin(), m_uids.end()), m_uids.end());",
     "std::unique(m_uids.begin(), m_uids.end());",
     "UIDMapTest.TestDuplicatesRemoved"),
    ("gio-channel-hides-closed", "common/include/public/email-common/async/GIOChannelWrapper.h",
     "	guint			m_watchWriteId;\n};",
     "	guint			m_watchWriteId;\n	bool			m_closed = false;\n};",
     "GIOChannelWrapperTest.TestIsClosedAfterShutdown"),
    ("smtp-validator-quits-before-reply", "smtp/src/SmtpValidator.cpp",
     "	// Reply before QUIT, as LoginSuccess() does.",
     "	RunState(State_SendQuitCommand);\n	// Reply before QUIT, as LoginSuccess() does.",
     "SmtpValidatorTest.TestLoginFailureRepliesBeforeQuit"),
    ("pop-cache-keeps-older-than-oldest", "pop/src/data/OldEmailsCache.cpp",
     "if (timestamp < m_oldestEmailTimestamp) {", "if (false) {",
     "OldEmailsCache"),
    # Wi-Fi whose online check failed must not carry the push connection
    ("wifi-onInternet-no-ignored", "common/src/network/NetworkStatus.cpp",
     'return value == "no";', "return false;",
     "NetworkStatusTest.WifiWithoutInternetLeavesPushToCellular"),
    ("onInternet-false-ignored", "common/src/network/NetworkStatus.cpp",
     "return !onInternet.boolValue();", "return false;",
     "NetworkStatusTest.BooleanOnInternet"),
    ("onInternet-unknown-taken-as-offline", "common/src/network/NetworkStatus.cpp",
     'return value == "no";', 'return value != "yes";',
     "NetworkStatusTest.UnrecognisedOnInternetIsIgnored"),
    # webOS OSE's cellular: "connected" and its data context's address
    ("wan-connected-flag-ignored", "common/src/network/NetworkStatus.cpp",
     'if(!hasState && status.get("connected", connectedFlag) && connectedFlag) {', "if(false) {",
     "NetworkStatusTest.CellularAloneCarriesPush"),
    ("wan-context-address-ignored", "common/src/network/NetworkStatus.cpp",
     "\t\tm_ipAddress = ContextIpAddress(status);", "",
     "NetworkStatusTest.CellularAddressFromConnectedContext"),
    ("wan-disconnected-context-taken", "common/src/network/NetworkStatus.cpp",
     'if(it->get("connected", connected) && !connected) {', "if(false) {",
     "NetworkStatusTest.CellularAddressFromConnectedContext"),
    # The status followed from the connection manager, not frozen at the
    # activity's start
    ("status-not-subscribed", "common/src/network/NetworkStatusMonitor.cpp",
     "void NetworkStatusMonitor::StartMonitoring()\n{\n\tSubscribe();",
     "void NetworkStatusMonitor::StartMonitoring()\n{",
     "NetworkStatusMonitorTest.FollowsWifiGoing"),
    ("activity-overrides-newer-status", "common/src/network/NetworkStatusMonitor.cpp",
     "if(m_hasDirectStatus) {", "if(false) {",
     "NetworkStatusMonitorTest.ActivityDoesNotOverrideNewerStatus"),
    ("status-not-asked-again", "common/src/network/NetworkStatusMonitor.cpp",
     "\t\tm_statusSlot.cancel();\n\t\tm_statusRequested = false;", "\t\tm_statusSlot.cancel();",
     "NetworkStatusMonitorTest.FallsBackToTheActivity"),
    # A failed EAS command must be released back to the CommandManager, or its
    # active slot leaks forever and the client wedges in State_Syncing (searchGal
    # and sendMail never dispatch). Deleting the Complete() call in Failure()
    # re-introduces the leak.
    ("eas-failure-does-not-complete", "eas/src/commands/EasCommand.cpp",
     "    Complete();\n}", "}",
     "EasCommandFailureTest"),
    # What the PIM upload writes, checked against a mailbox on Exchange Online
    # (EAS 16.1): a DtStamp makes the server refuse the event (Status 6); with
    # no Reminder element it gives a new event its default reminder; a removed
    # location has to be sent empty; an all-day event is local dates in the
    # database and UTC dates on the wire.
    ("eas-event-dtstamp-sent-in-16", "eas/src/data/EasEventAdapter.cpp",
     "    if (!v16) {\n        encoder.Text(EasTagCode::Calendar_DtStamp,",
     "    if (true) {\n        encoder.Text(EasTagCode::Calendar_DtStamp,",
     "EasPimEncoderTest.EventAdd16FollowsAscal"),
    ("eas-event-no-empty-reminder", "eas/src/data/EasEventAdapter.cpp",
     "        encoder.EmptyTag(EasTagCode::Calendar_Reminder);", "",
     "EasPimEncoderTest.EventWithoutUsableAlarmSendsEmptyReminder"),
    ("eas-event-alarm-duration-ignored", "eas/src/data/EasEventAdapter.cpp",
     "            case 'H': if (!inTime) return -1; minutes += n * 60; break;",
     "            case 'H': if (!inTime) return -1; minutes += n; break;",
     "EasPimEncoderTest.EventAlarmBecomesReminderMinutes"),
    ("eas-event-location-not-cleared", "eas/src/data/EasEventAdapter.cpp",
     "    } else if (!isAdd) {\n        // Left out, the server keeps",
     "    } else if (false) {\n        // Left out, the server keeps",
     "EasPimEncoderTest.EventChangeClearsLocation"),
    ("eas-allday-kept-in-server-form", "eas/src/data/EasEventAdapter.cpp",
     '    if (allDay && dbObj.get("dtstart", dayStart)', '    if (false && dbObj.get("dtstart", dayStart)',
     "EasPimLocalTimeTest.AllDayFromServerIsStoredInLocalForm"),
    ("eas-allday-sent-with-time-zone", "eas/src/data/EasEventAdapter.cpp",
     "    if (!(v16 && allDay)) {", "    if (true) {",
     "EasPimEncoderTest.AllDayEvent16HasNoTimeZoneAndNoTimeOfDay"),
    ("eas-address-type-not-a-token", "eas/src/data/EasContactAdapter.cpp",
     '        homeAddr.putString("type", "type_home");', '        homeAddr.putString("type", "home");',
     "EasPimEncoderTest.ContactAddressTypes"),
    ("eas-contact-note-wrong-property", "eas/src/data/EasContactAdapter.cpp",
     '        dbObj.putString("note", body.data());', '        dbObj.putString("notes", body.data());',
     "EasPimEncoderTest.ContactNoteIsTheAppsProperty"),
    ("eas-task-markup-note-uploaded", "eas/src/data/EasTaskAdapter.cpp",
     "        !IsMarkup(note)) {", "        true) {",
     "EasPimEncoderTest.TaskFallsBackToSummaryAndSkipsMarkup"),
    # What a calendar event takes from the server: a reminder of 0 minutes is
    # one at the start time, an HTML body becomes the text the Calendar app
    # shows, and that text is not sent back as the event's body unless it was
    # edited on the phone.
    ("eas-event-reminder-at-start-dropped", "eas/src/data/EasEventAdapter.cpp",
     'easData.get("reminder", reminder) && reminder >= 0) {', 'easData.get("reminder", reminder) && reminder > 0) {',
     "EasPimEncoderTest.ServerReminderBecomesAppAlarm"),
    ("eas-event-html-body-kept", "eas/src/data/EasEventAdapter.cpp",
     "        if (bodyType == 2 || IsHtmlBody(note)) {", "        if (false) {",
     "EasPimEncoderTest.HtmlBodyBecomesText"),
    ("eas-event-server-note-sent-back", "eas/src/data/EasEventAdapter.cpp",
     "                    NoteSum(std::string(note.data(), note.length())) == sum.data();", "                    false;",
     "EasPimEncoderTest.NoteFromTheServerIsNotSentBackUnlessEdited"),
    ("eas-reminder-text-taken-for-zero", SC,
     'if (!text.empty() && text.find_first_not_of("0123456789") == std::string::npos) {', "if (true) {",
     "SyncDownloadCalendarTest.ReminderAtStartTimeAndHtmlBody"),
    # The Sync upload flow, driven against a fake database and server. What
    # each rule is for is in the commit that added the upload: all of them
    # were found against Exchange Online.
    ("eas-upload-serverid-not-stamped", SC,
     "    StampUploadedServerIds();\n    if (m_completeDeferred) {", "    if (m_completeDeferred) {",
     "SyncUploadTest.AddReplyStampsServerId"),
    ("eas-new-item-change-not-mapped", SC,
     "            m_existingIds[it->second] = idIt->second;", "",
     "SyncUploadTest.ChangeForTheNewItemInTheSameReplyMergesIntoItsRow"),
    ("eas-watermark-ignores-deleted-rows", SC,
     "    if (deletedRev > maxRev) {", "    if (false) {",
     "SyncUploadTest.WatermarkIsTheHighestRevisionDeletedRowsIncluded"),
    ("eas-upload-batch-unlimited", SC,
     "    size_t room = m_uploadBatch;", "    size_t room = static_cast<size_t>(-1);",
     "SyncUploadTest.ChangesGoOutFiftyToARequest"),
    ("eas-next-batch-does-not-wait-for-writes", SC,
     "        if (m_writesPending > 0) {\n            m_waitingForWrites = true;",
     "        if (false) {\n            m_waitingForWrites = true;",
     "SyncUploadTest.ChangeInALaterReplyUpdatesTheRowAnEarlierOneCreated"),
    ("eas-refused-request-not-retried", SC,
     '            if (!RetryRefusedUpload()) {\n                Failure(MailError::INTERNAL_ERROR, "Sync protocol error");',
     '            if (true) {\n                Failure(MailError::INTERNAL_ERROR, "Sync protocol error");',
     "SyncUploadTest.RefusedRequestIsSentAgainInHalves"),
    ("eas-refused-collection-not-retried", SC,
     '            if (!RetryRefusedUpload()) {\n                Failure(MailError::INTERNAL_ERROR, "Invalid sync request");',
     '            if (true) {\n                Failure(MailError::INTERNAL_ERROR, "Invalid sync request");',
     "SyncUploadTest.RefusedCollectionIsSentAgainInHalves"),
    ("eas-upload-batch-stays-small", SC,
     "    m_uploadBatch = (m_uploadBatch * 2 < kUploadBatch) ? m_uploadBatch * 2 : kUploadBatch;", "",
     "SyncUploadTest.BatchGrowsBackAfterARefusal"),
    ("eas-resent-add-not-dropped", SC,
     "        if (isAdd && m_respStatus == 7 && !m_respClientId.empty()) {", "        if (false) {",
     "SyncUploadTest.AddTheServerAlreadyHasIsReplacedByItsCopy"),
    ("eas-change-without-row-stored", SC,
     "        if (i >= m_serverAdds.size() && m_existingIdsComplete) {", "        if (false) {",
     "SyncDownloadTest.ServerChangeWithoutARowIsIgnored"),
    ("eas-conflict-option-dropped", SC,
     "        encoder.TextInt(EasTagCode::AirSync_Conflict, 0);", "",
     "SyncUploadTest.ConflictOptionOnlyWithLocalChanges"),
    ("eas-conflict-option-always-sent", SC,
     "    if (!m_localAdds.empty() || !m_localChanges.empty() || !m_localDeletes.empty()) {\n"
     "        encoder.TextInt(EasTagCode::AirSync_Conflict, 0);",
     "    if (true) {\n        encoder.TextInt(EasTagCode::AirSync_Conflict, 0);",
     "SyncUploadTest.ConflictOptionOnlyWithLocalChanges"),
    ("eas-unacknowledged-upload-marked", SC,
     "            m_uploadUnacknowledged = true;", "",
     "SyncUploadTest.EmptyReplyToChangesMarksNothingUploaded"),
    ("eas-invalid-sync-key-kept", SC,
     '            if (!ResetInvalidSyncKey("Invalid sync key")) {', "            if (true) {",
     "SyncUploadTest.InvalidSyncKeyIsForgottenAndTheCommandFails"),
    ("eas-unsynced-delete-uploaded", SC,
     "        if (!haveServerId) {\n            return;  // created and deleted here",
     "        if (false) {\n            return;  // created and deleted here",
     "SyncUploadTest.RowsChangedSinceTheWatermarkAreSent"),
    ("eas-other-folders-rows-uploaded", SC,
     "    if (hasFolder ? (rowFolder != m_folderId) : !m_isDefaultFolder) {\n        return;",
     "    if (false) {\n        return;",
     "SyncUploadTest.UserCreatedFolderUploadsOnlyItsOwnRows"),
    ("eas-other-folders-rows-listed-as-pending", SC,
     "            if (hasFolder ? (rowFolder != m_folderId) : !m_isDefaultFolder) {\n                continue;",
     "            if (false) {\n                continue;",
     "SyncUploadTest.UserCreatedFolderDoesNotListAnotherFoldersNewRow"),
    ("eas-recipient-cache-uploads", SC,
     "                m_upsyncEligible = m_isDefaultFolder || type == 13 || type == 14 || type == 15;",
     "                m_upsyncEligible = true;",
     "SyncUploadGatherTest.RecipientCacheFolderNeverUploads"),
    ("eas-priming-carries-changes", SC,
     "    if (m_syncKey.empty() || m_syncKey == \"0\") {\n        // Priming request: the server takes no client commands with SyncKey 0.",
     "    if (false) {\n        // Priming request: the server takes no client commands with SyncKey 0.",
     "SyncUploadTest.PrimingRequestCarriesNoChangesTheNextOneDoes"),
    ("eas-contacts-primed-no-supported", SC,
     "        EasContactAdapter::EncodeSupported(encoder);\n", "",
     "SyncUploadContactsTest.CollectionIsPrimedAgainWithSupportedOnce"),
    # A gather that failed must not move the watermark over what it missed
    ("eas-failed-gather-moves-watermark", SC,
     "    if (m_uploadUnacknowledged || m_gatherFailed) {", "    if (m_uploadUnacknowledged) {",
     "SyncUploadTest.FailedGatherLeavesTheChangesForTheNextSync"),
    ("eas-half-gather-uploaded", SC,
     "        m_localAdds.clear();\n        m_localChanges.clear();\n        m_localDeletes.clear();\n"
     "        m_clientIdToId.clear();\n        m_ownRevs.clear();\n        m_gatherFailed = true;\n"
     "        BuildAndSendRequest();",
     "        m_gatherFailed = true;\n        BuildAndSendRequest();",
     "SyncUploadTest.GatherFailingHalfWayUploadsNothing"),
    # A slot used again from its own handler has to be cancelled first, or
    # db8 links it into two signals (the crash fixed in imlibpurpleservice).
    ("eas-gather-page-slot-not-cancelled", SC,
     "    // May be called from this slot's own handler (next page).\n    m_getLocalChangesSlot.cancel();",
     "    // May be called from this slot's own handler (next page).",
     "SyncUploadTest.GatherReadsEveryPage"),
    ("eas-lookup-page-slot-not-cancelled", SC,
     "            m_getExistingIdsSlot.cancel();", "",
     "SyncDownloadTest.ExistingRowsAreLookedUpPageByPage"),
    ("eas-email-attachments-dropped", SC,
     "            AppendAttachmentParts(dbObj);", "",
     "SyncDownloadEmailTest.MessageIsStoredWithItsHeadersAndAttachments"),
    # The queries behind it, as the real DatabaseInterface sends them
    ("eas-local-changes-miss-deleted-rows", DBI,
     "    err = query.includeDeleted();\n    MojErrCheck(err);\n\n    query.limit(500);   // db8's max page size; the caller pages the rest",
     "    query.limit(500);   // db8's max page size; the caller pages the rest",
     "DatabaseInterfaceTest.LocalChangesAreReadFromTheWatermarkDeletedRowsIncluded"),
    ("eas-highest-revision-read-forwards", DBI,
     "    query.desc(true);", "",
     "DatabaseInterfaceTest.HighestRevisionIsOneRowReadBackwards"),
    # Changes made while a sync runs, and rows made before the first one
    ("eas-edit-while-syncing-not-noticed", "eas/src/commands/SyncCommand.cpp",
     "            if (!row.get(UpsyncRevProp(), rev) || m_ownRevs.count(rev) > 0) {",
     "            if (true) {",
     "SyncUploadTest.EditMadeWhileSyncingIsUploadedByTheNextSync"),
    ("eas-own-writes-taken-for-edits", "eas/src/commands/SyncCommand.cpp",
     '        if (it->get("rev", rev)) {', '        if (false) {',
     "SyncUploadTest.SyncWithoutOtherChangesStoresTheHighestRevision"),
    ("eas-server-delete-taken-for-ours", "eas/src/commands/SyncCommand.cpp",
     "            m_ownDeletedServerIds.insert(m_serverDeletes.begin(), m_serverDeletes.end());", "",
     "SyncUploadTest.DeleteMadeWhileSyncingIsUploadedByTheNextSync"),
    ("eas-pending-rows-not-read", "eas/src/commands/SyncCommand.cpp",
     "    if (db && kind && !m_pendingIds.empty()) {", "    if (false) {",
     "SyncUploadTest.EditOfAnotherRowWhileSyncingIsUploadedByTheNextSync"),
    ("eas-pending-deletes-not-sent", "eas/src/commands/SyncCommand.cpp",
     "    for (size_t i = 0; i < m_pendingDeleteServerIds.size(); ++i) {",
     "    for (size_t i = 0; false; ++i) {",
     "SyncUploadTest.DeleteMadeWhileSyncingIsUploadedByTheNextSync"),
    ("eas-new-row-unknown-to-a-later-reply", "eas/src/commands/SyncCommand.cpp",
     "            m_existingIds[(*newServerIds)[i]] = id;", "            (void)id;",
     "SyncUploadTest.ChangeInALaterReplyUpdatesTheRowAnEarlierOneCreated"),
    ("eas-first-sync-uploads-server-rows", "eas/src/commands/SyncCommand.cpp",
     "            if (!m_upsyncEnabled && (deleted || haveServerId)) {",
     "            if (false) {",
     "SyncUploadTest.FolderWithoutWatermarkUploadsNothingAndGetsOne"),
    ("eas-too-many-pending-rows-listed", "eas/src/commands/SyncCommand.cpp",
     "    if (others > kMaxPendingRows) {", "    if (others > kMaxPendingRows && m_otherChangeRev < 0) {",
     "SyncUploadTest.TooManyRowsToNameHoldTheWatermarkBack"),
    # The account state machine of EasClient (eas/test/client/EasClient*Test.cpp).
    # A syncAccount that makes the client used to be dropped, and every one
    # after it, until something seeded the client.
    ("eas-client-cold-sync-dropped", EC,
     "            m_syncAfterFolderSync = true;\n            CheckQueue();\n", "",
     "EasClientSyncTest.SyncAccountOnAColdClientLoadsTheAccountThenSyncs"),
    ("eas-client-cold-sync-not-run-after-load", EC,
     "    if ((m_syncAfterFolderSync || !m_foldersToSync.empty()) && m_state == State_Idle) {", "    if (false) {",
     "EasClientSyncTest.SyncAccountOnAColdClientLoadsTheAccountThenSyncs"),
    # The same for a syncFolder, with its reset flag
    ("eas-client-cold-syncfolder-dropped", EC,
     "        case State_FolderSyncing:\n            notReady = true;", "        case State_FolderSyncing:\n            notReady = false;",
     "EasClientSyncTest.SyncFolderOnAColdClientLoadsTheAccountThenSyncsThatFolder"),
    ("eas-client-cold-syncfolder-loses-reset", EC,
     "        deferred.reset = reset;", "        deferred.reset = false;",
     "EasClientSyncTest.ARememberedSyncFolderKeepsItsResetFlag"),
    ("eas-client-cold-syncfolder-second-reset-lost", EC,
     "            m_foldersToSync[i].reset = m_foldersToSync[i].reset || reset;", "",
     "EasClientSyncTest.RepeatedSyncFolderOnAColdClientSyncsOnce"),
    ("eas-client-cold-syncfolder-next-to-account-sync", EC,
     "        SyncAccount();\n        return;\n    }\n\n    for (size_t i = 0; i < folders.size(); ++i) {",
     "        SyncAccount();\n    }\n\n    for (size_t i = 0; i < folders.size(); ++i) {",
     "EasClientSyncTest.ARememberedSyncFolderIsPartOfARememberedSyncAccount"),
    ("eas-client-cold-syncfolder-reset-not-carried", EC,
     "            if (!folders[i].reset) {", "            if (folders[i].reset) {",
     "EasClientSyncTest.ARememberedSyncFolderIsPartOfARememberedSyncAccount"),
    # An idle client that never read its folders reads them, once
    ("eas-client-idle-sync-without-folders", EC,
     "        if (m_folders.empty() && !m_foldersLoaded && m_dbInterface) {", "        if (false) {",
     "EasClientSyncTest.SyncAccountOnAnIdleClientWithoutFoldersReadsThemFirst"),
    ("eas-client-idle-syncfolder-without-folders", EC,
     "            notReady = m_folders.empty() && !m_foldersLoaded && m_dbInterface;", "            notReady = false;",
     "EasClientSyncTest.SyncFolderOnAnIdleClientWithoutFoldersReadsThemFirst"),
    ("eas-client-folders-read-for-ever", EC,
     "    m_foldersLoaded = true;\n    if (m_state == State_Idle) {\n        RunDeferredSyncs();\n    }\n    return MojErrNone;",
     "    if (m_state == State_Idle) {\n        RunDeferredSyncs();\n    }\n    return MojErrNone;",
     "the database never goes idle"),
    # A failed step of the handshake is asked for again by the next request,
    # and not before
    ("eas-client-failed-options-parks", EC,
     "    if (m_state == State_GettingOptions && name == \"Options\") {", "    if (false) {",
     "EasClientStateTest.TheNextSyncAccountRetriesAFailedOptions"),
    ("eas-client-failed-provision-parks", EC,
     "    if (m_state == State_Provisioning && name == \"Provision\") {", "    if (false) {",
     "EasClientStateTest.TheNextSyncAccountRetriesAFailedProvision"),
    ("eas-client-failed-foldersync-parks", EC,
     "    if (m_state == State_FolderSyncing && name == \"FolderSync\") {", "    if (false) {",
     "EasClientStateTest.TheNextSyncFolderRetriesAFailedFolderSync"),
    ("eas-client-failed-step-sent-again-at-once", EC,
     "        SetState(State_NeedsProvision);\n        return;\n    }\n    if (m_state == State_FolderSyncing",
     "        SetState(State_NeedsProvision);\n    }\n    if (m_state == State_FolderSyncing",
     "EasClientStateTest.AFailedProvisionStopsTheHandshakeThere"),
    ("eas-client-any-completion-steps-back", EC,
     "    if (m_state == State_Provisioning && name == \"Provision\") {", "    if (m_state == State_Provisioning) {",
     "EasClientStateTest.ACompletedStepOfAnotherKindDoesNotStepBack"),
    # FolderSync status 9: again from key 0, once
    ("eas-foldersync-invalid-key-not-retried", FS,
     "        GetClient().FolderSyncKeyInvalid();\n        Run();", "        GetClient().FolderSyncKeyInvalid();",
     "EasClientStateTest.ARefusedFolderSyncKeyIsRetriedFromZero"),
    ("eas-foldersync-invalid-key-retried-for-ever", FS,
     "    } else if (m_status == 9 && !m_retriedInvalidKey) {", "    } else if (m_status == 9) {",
     "EasClientStateTest.ASecondRefusedFolderSyncKeyFailsTheCommand"),
    ("eas-foldersync-invalid-key-kept-by-client", FS,
     "        GetClient().FolderSyncKeyInvalid();\n", "",
     "EasClientStateTest.ARefusedFolderSyncKeyIsRetriedFromZero"),
    ("eas-foldersync-refused-answer-folders-kept", FS,
     "        m_status = 0;\n        m_addedFolders.clear();\n", "        m_status = 0;\n",
     "EasClientStateTest.ARefusedFolderSyncAnswerLeavesNoFoldersBehind"),
    # Push: what the answers to a Ping lead to
    ("eas-ping-quiet-heartbeat-not-followed", EC,
     "    if (m_state == State_Idle && drained && m_pushWanted && !m_pingActive) {", "    if (false) {",
     "EasClientPingTest.AQuietHeartbeatIsFollowedByTheNextPing"),
    ("eas-ping-changes-not-synced", EC,
     "        QueueFolderSync(changed[i]);\n", "",
     "EasClientPingTest.ChangesOnTheServerAreSynced"),
    ("eas-ping-changed-folder-synced-twice", EC,
     "                if (std::find(changed.begin(), changed.end(), j) == changed.end()) {", "                if (true) {",
     "EasClientPingTest.SeveralChangedFoldersAreEachSyncedOnce"),
    ("eas-ping-unknown-folder-ignored", EC,
     "        unknown = unknown || !found;\n", "",
     "EasClientPingTest.AChangeInAnUnknownFolderFetchesTheFolderListFirst"),
    ("eas-ping-changes-without-folder-ignored", EC,
     "        // \"Changes\" without saying where: look everywhere.\n        SyncAccount();\n",
     "        // \"Changes\" without saying where: look everywhere.\n",
     "EasClientPingTest.ChangesWithoutAFolderSyncTheAccount"),
    ("eas-ping-response-folder-not-read", PC,
     "                if (m_inFolders) {", "                if (false) {",
     "EasClientPingTest.ChangesOnTheServerAreSynced"),
    ("eas-ping-id-element-not-read", PC,
     "                if (m_inFolders && m_inFolder) {", "                if (false) {",
     "EasClientPingTest.AChangedFolderGivenAsAnIdElementIsSyncedToo"),
    ("eas-ping-foldersync-leaves-ping-active", EC,
     "    if (m_pingActive && TakePingResult()) {", "    if (false) {",
     "EasClientPingTest.APingCanAskForAFolderSync"),
    ("eas-ping-late-result-acted-on", EC,
     "    if (!m_pingActive || m_state != State_Pinging) {", "    if (false) {",
     "EasClientPingTest.AResultNobodyWaitsForIsNotActedOn"),
    ("eas-ping-without-folders-sent", EC,
     "    if (watched.empty()) {", "    if (false) {",
     "EasClientPingTest.WithNothingToWatchThereIsNoPing"),
    # A Ping makes way: it is cancelled, on the wire too
    ("eas-ping-not-cancelled-by-command", EC,
     "    if (m_pingActive && command.get() != m_pingCommand.get()) {\n        InterruptPing();\n    }\n", "",
     "EasClientPingTest.ACommandThatIsQueuedCancelsThePing"),
    ("eas-ping-cancel-is-a-flag-only", EC,
     "        m_pingCommand->Cancel();\n", "",
     "EasClientPingTest.StopPingCancelsThePingAndReturnsTheClientToIdle"),
    ("eas-ping-cancel-does-not-stop-transfer", ECM,
     "    EasCommand::Cancel();\n    AbortTransfer();\n", "    EasCommand::Cancel();\n",
     "EasClientPingTest.StopPingCancelsThePingAndReturnsTheClientToIdle"),
    ("eas-transfer-progress-ignores-abort", ECM,
     "    return cmd->m_abortTransfer.load() ? 1 : 0;", "    return 0;",
     "EasClientWirePingTest.StopPingEndsTheTransferOnTheWire"),
    ("eas-transfer-progress-not-switched-on", ECM,
     "    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);\n", "",
     "EasClientWirePingTest.StopPingEndsTheTransferOnTheWire"),
    ("eas-transfer-abort-loses-to-answer", ECM,
     "    if (m_abortTransfer.load()) {\n        // Stopped on purpose.", "    if (false) {\n        // Stopped on purpose.",
     "EasClientPingTest.ACancelledCommandOfAnotherKindFailsAsCancelled"),
    ("eas-transfer-timeout-fixed", ECM,
     "    curl_easy_setopt(curl, CURLOPT_TIMEOUT, GetTransferTimeoutSeconds());", "    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);",
     "EasClientWirePingTest.ATransferThatTakesLongerThanItMayFailsThePing"),
    ("eas-ping-timeout-shorter-than-heartbeat", PCH,
     "    virtual long GetTransferTimeoutSeconds() const { return m_heartbeatInterval + 30; }",
     "    virtual long GetTransferTimeoutSeconds() const { return 30; }",
     "EasClientPingTest.ThePingsTransferMayTakeAsLongAsTheHeartbeat"),
    ("eas-ping-cancelled-runs-anyway", PC,
     "    if (m_cancelled) {\n        // Cancelled while it waited its turn", "    if (false) {\n        // Cancelled while it waited its turn",
     "EasClientPingTest.APingCancelledBeforeItRanSendsNothing"),
    ("eas-ping-stop-keeps-push-wanted", EC,
     "    m_pushWanted = false;\n    m_pingRetryPending = false;\n", "    m_pingRetryPending = false;\n",
     "EasClientPingTest.StopPingCancelsThePingAndReturnsTheClientToIdle"),
    ("eas-ping-sync-during-ping-ignored", EC,
     "    if (m_state == State_Pinging) {\n        // Push is waiting on the server", "    if (false) {\n        // Push is waiting on the server",
     "EasClientPingTest.ASyncAccountDuringAPingSyncsAndPushGoesOn"),
    ("eas-ping-seed-leaves-ping-out", EC,
     "    InterruptPing();\n    SetState(State_GettingAccount);", "    SetState(State_GettingAccount);",
     "EasClientPingTest.ATokenRefreshDuringAPingEndsItAndPushGoesOn"),
    ("eas-ping-error-leaves-ping-out", EC,
     "    // No Ping is waited for in State_Error.\n    InterruptPing();\n", "",
     "EasClientPingTest.AnAccountErrorEndsThePing"),
    # A Ping that fails or comes back at once: never in a loop
    ("eas-ping-failed-ping-followed-at-once", EC,
     "    SchedulePingRetry();\n}\n\nvoid EasClient::PingHeartbeatChanged", "}\n\nvoid EasClient::PingHeartbeatChanged",
     "EasClientPingTest.AFailedPingIsFollowedByTheNextOnlyAfterAWait"),
    ("eas-ping-wait-does-not-grow", EC,
     "    const int seconds = PingRetryBaseSeconds() << steps;", "    const int seconds = PingRetryBaseSeconds();",
     "EasClientPingTest.AfterFiveRefusalsPushStopsWithAnAccountError"),
    ("eas-ping-wait-grows-without-end", EC,
     "    } else if (steps > kPingMaxBackoffSteps) {\n        steps = kPingMaxBackoffSteps;\n    }", "    }",
     "EasClientPingTest.ALostConnectionIsRetriedForAsLongAsPushIsWanted"),
    ("eas-ping-never-gives-up", EC,
     "    if (error != MailError::CONNECTION_FAILED && m_pingFailures >= kPingMaxFailures) {", "    if (false) {",
     "EasClientPingTest.AfterFiveRefusalsPushStopsWithAnAccountError"),
    ("eas-ping-gives-up-on-lost-connection", EC,
     "    if (error != MailError::CONNECTION_FAILED && m_pingFailures >= kPingMaxFailures) {",
     "    if (m_pingFailures >= kPingMaxFailures) {",
     "EasClientPingTest.ALostConnectionIsRetriedForAsLongAsPushIsWanted"),
    ("eas-ping-failures-never-forgotten", EC,
     "    m_pingFailures = 0;\n    if (MonotonicSeconds()", "    if (MonotonicSeconds()",
     "EasClientPingTest.AnAnsweredPingForgetsTheFailuresBeforeIt"),
    ("eas-ping-push-error-never-taken-back", EC,
     "        m_pushErrorReported = false;\n        ClearAccountError();\n", "        m_pushErrorReported = false;\n",
     "EasClientPingTest.AfterFiveRefusalsPushStopsWithAnAccountError"),
    ("eas-ping-quick-no-changes-loops", EC,
     "    if (m_pingQuickReturns > 0 && m_pingQuickReturns < kPingQuickLimit) {\n        m_pingQuickReturns = kPingQuickLimit;\n    }\n", "",
     "EasClientPingTest.AServerThatAnswersAtOnceIsNotAskedInALoop"),
    ("eas-ping-quick-changes-loop", EC,
     "    if (m_pingQuickReturns >= kPingQuickLimit) {\n        // The server keeps answering at once.",
     "    if (false) {\n        // The server keeps answering at once.",
     "EasClientPingTest.ChangesReportedAtOnceAgainAndAgainSlowThePingDown"),
    ("eas-ping-quick-count-never-reset", EC,
     "    } else {\n        m_pingQuickReturns = 0;\n    }", "    }",
     "EasClientPingTest.AServerThatAnswersAtOnceIsNotAskedInALoop"),
    ("eas-ping-wait-cut-short", EC,
     "    if (m_pingRetryPending) {\n        // The last Ping failed", "    if (false) {\n        // The last Ping failed",
     "EasClientPingTest.AWaitIsNotCutShort"),
    ("eas-ping-wait-ends-into-a-sync", EC,
     "    if (m_pushWanted && !m_pingActive && m_state == State_Idle) {\n        SendPing();", "    if (true) {\n        SendPing();",
     "EasClientPingTest.AWaitThatEndsDuringASyncLeavesThePingToTheSync"),
    ("eas-ping-stop-leaves-wait", EC,
     "    m_pushWanted = false;\n    m_pingRetryPending = false;\n", "    m_pushWanted = false;\n",
     "EasClientPingTest.StopPingEndsAWaitToo"),
    ("eas-ping-late-failure-starts-wait", EC,
     "    if (!m_pingActive) {\n        return;\n    }\n    m_pingActive = false;\n    m_pingCommand.reset();\n    if (m_state == State_Pinging) {",
     "    m_pingActive = false;\n    m_pingCommand.reset();\n    if (m_state == State_Pinging) {",
     "EasClientPingTest.AFailureAfterStopPingStartsNoWait"),
    ("eas-ping-timer-outlives-client", EC,
     "    // The timer has this client's address.\n    DisarmPingRetry();\n", "",
     "AddressSanitizer: heap-use-after-free"),
    # The heartbeat the server wants
    ("eas-ping-heartbeat-not-taken-over", PC,
     "                m_client.PingHeartbeatChanged(m_serverHeartbeat);\n", "",
     "EasClientPingTest.TheServersHeartbeatIsTakenOver"),
    ("eas-ping-heartbeat-asked-for-ever", PC,
     "            if (m_serverHeartbeat > 0 && !m_heartbeatAdjusted) {", "            if (m_serverHeartbeat > 0) {",
     "EasClientPingTest.AHeartbeatRefusedTwiceFailsThePing"),
    ("eas-ping-heartbeat-zero-asked-again", PC,
     "            if (m_serverHeartbeat > 0 && !m_heartbeatAdjusted) {", "            if (!m_heartbeatAdjusted) {",
     "EasClientPingTest.AHeartbeatRefusedWithoutAnotherFailsThePing"),
    ("eas-ping-heartbeat-zero-taken-over", EC,
     "    if (seconds > 0) {\n        MojLogInfo(m_log, \"Ping heartbeat for", "    if (true) {\n        MojLogInfo(m_log, \"Ping heartbeat for",
     "EasClientPingTest.AHeartbeatOfZeroOrLessIsNotTakenOver"),
    ("eas-ping-status-of-earlier-answer-kept", PC,
     "    m_status = 0;\n", "",
     "EasClientPingTest.AnAnswerWithoutAStatusIsAnError"),
    # One request per slot: a second seed, read or purge replaces the first
    ("eas-client-account-lookup-on-two-requests", EC,
     "    m_getAccountSlot.cancel();\n    MojErr err = m_dbInterface->GetAccount(",
     "    MojErr err = m_dbInterface->GetAccount(",
     "EasClientSeedTest.ASecondSeedBeforeTheFirstIsAnsweredReplacesIt"),
    ("eas-client-folder-lookup-on-two-requests", EC,
     "    m_loadFoldersSlot.cancel();  // as in GetAccountFromDatabase(): one request per slot\n", "",
     "EasClientSeedTest.FoldersAskedForTwiceAreLoadedOnce"),
    ("eas-client-credentials-read-on-two-requests", EC,
     "        m_readCredsSlot.cancel();  // an earlier request not answered yet is replaced\n", "",
     "EasClientCredentialsTest.ASecondReadReplacesTheFirst"),
    ("eas-client-purge-lookup-on-two-requests", EC,
     "    m_purgeFoldersSlot.cancel();\n", "",
     "EasClientPurgeTest.APurgeAskedForTwiceStartsOverCleanly"),
    # null is no token
    ("eas-client-null-token-taken-as-text", EC,
     "    if (!obj.get(key, value) || value.type() != MojObject::TypeString) {",
     "    if (!obj.get(key, value)) {",
     "EasClientCredentialsTest.WithoutATokenTheAccountIsInError"),
    # A token refresh updates the one record and does not provision again
    ("eas-client-refresh-forgets-the-record", EC,
     "            merged->FromDatabase(accountObj);\n", "",
     "EasClientSeedTest.ATokenRefreshOnAColdClientUpdatesTheRecordAndSyncs"),
    ("eas-client-refresh-keeps-old-token", EC,
     "            if (!seed->GetAccessToken().empty())  merged->SetAccessToken(seed->GetAccessToken());\n", "",
     "EasClientSeedTest.ATokenRefreshOnAColdClientUpdatesTheRecordAndSyncs"),
    # One account record: saves are serialised and carry _id and _rev
    ("eas-client-saves-in-parallel", EC,
     "    if (m_saveInFlight) {\n        m_saveAgain = true;\n        return;\n    }\n", "",
     "EasClientSaveTest.SavesDuringASaveAreFoldedIntoOne"),
    ("eas-client-save-forgets-rev", EC,
     "                m_account->SetRev(rev);", "",
     "EasClientSaveTest.EverySaveAfterTheFirstUpdatesTheSameRecord"),
    # What is synced and watched, and when the push runs
    ("eas-client-notes-folder-synced", EC,
     "            continue;\n        }\n\n        MojRefCountedPtr<SyncCommand> cmd = CreateSyncCommand(folder.GetId());",
     "        }\n\n        MojRefCountedPtr<SyncCommand> cmd = CreateSyncCommand(folder.GetId());",
     "EasClientSyncTest.SyncAccountSyncsEveryFolderOfASyncedClass"),
    ("eas-client-push-on-a-schedule", EC,
     "    if (m_account && !m_account->IsPush()) {", "    if (false) {",
     "EasClientSyncTest.AnAccountOnAScheduleDoesNotPush"),
    ("eas-client-more-available-ignored", EC,
     "    if (moreAvailable && folder) {", "    if (false) {",
     "EasClientSyncTest.MoreAvailableQueuesTheNextWindowWithTheNewKey"),
    ("eas-client-folders-doubled-by-refetch", EC,
     "                m_folders[j] = folders[i];\n                replaced = true;",
     "                m_folders[j] = folders[i];",
     "EasClientFolderTest.FolderSyncRequiredFetchesTheListAgainWithoutDoublingIt"),
    ("eas-client-duplicate-folder-rows-loaded", EC,
     "                    if (m_folders[i].GetServerId() == folder.GetServerId()) {",
     "                    if (false) {",
     "EasClientSeedTest.DuplicateFolderRecordsAreLoadedOnce"),
    # An account without a server has no URL to send OPTIONS to
    ("eas-options-sent-without-a-server", "eas/src/commands/OptionsCommand.cpp",
     "        if (!url.empty() && url.find(\"/Microsoft-Server-ActiveSync\") == std::string::npos) {\n"
     "            if (url[url.length() - 1] != '/') {",
     "        if (url.find(\"/Microsoft-Server-ActiveSync\") == std::string::npos) {\n"
     "            if (!url.empty() && url[url.length() - 1] != '/') {",
     "EasClientStateTest.AnAccountWithoutARecordStartsBlankAndStopsAtOptions"),
    # The bus methods (eas/test/dispatcher). A field of the wrong type is not
    # there: db8 turns null into the text "null", which went out as the token
    ("eas-dispatcher-null-token-taken-as-text", ED,
     "    if (!obj.get(key, value) || value.type() != MojObject::TypeString) {",
     "    if (!obj.get(key, value)) {",
     "EasDispatcherAccountTest.AccountUpdatedWithoutATokenAsksTheAccountsService"),
    ("eas-dispatcher-client-for-any-account-id", ED,
     "    if (!payload.get(\"accountId\", value) || value.type() != MojObject::TypeString) {",
     "    if (!payload.get(\"accountId\", value)) {",
     "EasDispatcherTest.AnAccountIdThatIsNotAStringIsMissing"),
    # createBridgeAccount: a request that could not be sent left it "in
    # progress" for good
    ("eas-dispatcher-bridge-stuck-after-failed-send", ED,
     "        m_pendingCreateMsg.reset();\n        m_pendingServer.clear();",
     "        m_pendingServer.clear();",
     "EasDispatcherBridgeTest.ARequestThatCannotBeSentFailsTheCallAndFreesTheNext"),
    ("eas-dispatcher-bridge-account-not-seeded", ED,
     "        GetOrCreateClient(accountId)->SeedAccount(account);\n", "",
     "EasDispatcherBridgeTest.TheNewAccountIsSeededAndTheCallerGetsItsId"),
    # accountCreated / accountUpdated / accountDeleted
    ("eas-dispatcher-device-id-over-32", ED,
     "        if (deviceId.size() > 32) deviceId.resize(32);   // EAS DeviceId <= 32 chars\n    }\n"
     "    if (deviceType.empty())",
     "    }\n    if (deviceType.empty())",
     "EasDispatcherAccountTest.TheDeviceIdIsMadeFromTheAccountId"),
    ("eas-dispatcher-keystore-not-asked", ED,
     "    if (!accessToken.empty() || !password.empty()) {", "    if (true) {",
     "EasDispatcherAccountTest.AccountCreatedWithoutATokenAsksTheAccountsService"),
    ("eas-dispatcher-refreshed-token-not-applied", ED,
     "    if (!accessToken.empty()) {\n        MojLogInfo(m_log, \"AccountUpdated: applying",
     "    if (false) {\n        MojLogInfo(m_log, \"AccountUpdated: applying",
     "EasDispatcherAccountTest.AccountUpdatedPutsTheNewTokenInTheOneRecord"),
    ("eas-dispatcher-deleted-account-keeps-data", ED,
     "    client->PurgeAccountData();\n", "",
     "EasDispatcherAccountTest.AccountDeletedRemovesTheAccountsDataAndStopsItsPush"),
    ("eas-dispatcher-meeting-response-any-number", ED,
     "    if (response < 1 || response > 3) {", "    if (response < 1) {",
     "EasDispatcherMailTest.MeetingResponseNeedsTheMailAndOneOfTheThreeAnswers"),
    # downloadAttachment
    ("eas-dispatcher-attachment-path-in-every-part", ED,
     "            if (GetStr(part, \"_id\") == m_partId) {\n                part.putString(\"path\", m_path.c_str());",
     "            if (true) {\n                part.putString(\"path\", m_path.c_str());",
     "EasDispatcherAttachmentTest.TheAttachmentIsFetchedWrittenAndItsPathStored"),
    ("eas-dispatcher-attachment-name-as-sent", ED,
     "                                 AttSanitize(m_partId) + \".\";", "                                 m_partId + \".\";",
     "EasDispatcherAttachmentTest.TheFileNameComesFromTheMailThePartAndTheType"),
    ("eas-dispatcher-attachment-unanswered-without-merge", ED,
     "            MojLogWarning(m_log, \"DownloadAttachment: db merge could not be issued (%d)\", (int)err);\n"
     "            ReplyFinal();\n",
     "            MojLogWarning(m_log, \"DownloadAttachment: db merge could not be issued (%d)\", (int)err);\n",
     "EasDispatcherAttachmentTest.ThePathIsGivenEvenWhenItCannotBeStored"),
    # downloadAttachment: a range at a time
    ("eas-fetch-always-the-first-range", ED,
     "        fetch->NextRange(m_bytes);", "        fetch->NextRange(0);",
     "EasDispatcherAttachmentTest.AnAttachmentLargerThanARangeIsFetchedARangeAtATime"),
    ("eas-fetch-first-range-is-all", ED,
     "            complete = m_bytes >= fetch->GetTotal();", "            complete = true;",
     "EasDispatcherAttachmentTest.AnAttachmentLargerThanARangeIsFetchedARangeAtATime"),
    ("eas-fetch-any-range-is-the-next", ED,
     "        if (fetch->HasRange() ? fetch->GetRangeStart() != m_bytes : m_bytes != 0) {", "        if (false) {",
     "EasDispatcherAttachmentTest.ADownloadThatFailsHalfWayLeavesNothing"),
    ("eas-fetch-failed-download-leaves-its-file", ED,
     "        DiscardFile();\n        ReplyError(MojErrInternal, text);", "        ReplyError(MojErrInternal, text);",
     "EasDispatcherAttachmentTest.ADownloadThatFailsHalfWayLeavesNothing"),
    ("eas-fetch-goes-on-for-a-stopped-account", ED,
     "        if (m_client->IsStopped()) {\n            // The account was deleted", "        if (false) {\n            // The account was deleted",
     "EasDispatcherAttachmentTest.AnAccountTakenOutOfServiceStopsTheDownload"),
    ("eas-fetch-no-end-to-an-attachment", ED,
     "        if ((fetch->HasTotal() && fetch->GetTotal() > kMaxAttachmentBytes)", "        if ((false)",
     "EasDispatcherAttachmentTest.AnAnswerThatIsNotWhatItSaysIsRefused"),
    ("eas-fetch-base64-asked-for", "eas/src/commands/FetchCommand.cpp",
     "    headers.push_back(\"MS-ASAcceptMultiPart: T\");\n", "",
     "EasDispatcherAttachmentTest.TheAttachmentIsFetchedWrittenAndItsPathStored"),
    ("eas-fetch-multipart-parts-believed", "eas/src/commands/FetchCommand.cpp",
     "        if (offset < headerEnd || offset > body.size() || length > body.size() - offset) {",
     "        if (offset < headerEnd) {",
     "EasDispatcherAttachmentTest.AnAnswerThatIsNotWhatItSaysIsRefused"),
    ("eas-fetch-multipart-type-as-wbxml", "eas/src/commands/FetchCommand.cpp",
     "    const bool multipart = ResponseIsMultipart();", "    const bool multipart = false;",
     "EasDispatcherAttachmentTest.AnAttachmentLargerThanARangeIsFetchedARangeAtATime"),
    # A client out of service: Shutdown(), Disable()/Enable()
    ("eas-stop-waiting-commands-left", EC,
     "        command->Failure(MailError::CONNECTION_FAILED, \"Request cancelled\");\n", "",
     "EasClientShutdownTest.WhatWaitsIsFailedAndWhatRunsIsCancelled"),
    ("eas-stop-running-commands-left", EC,
     "        (*it)->Cancel();\n", "",
     "EasClientShutdownTest.WhatWaitsIsFailedAndWhatRunsIsCancelled"),
    ("eas-stop-remembered-sync-kept", EC,
     "    m_syncAfterFolderSync = false;\n    m_foldersToSync.clear();\n    m_credentialsAccount.reset();\n",
     "    m_credentialsAccount.reset();\n",
     "EasClientShutdownTest.ALookupThatIsOutIsDropped"),
    ("eas-stop-token-read-left-out", EC,
     "    m_getAccountSlot.cancel();\n    m_readCredsSlot.cancel();\n", "    m_getAccountSlot.cancel();\n",
     "EasClientEnableTest.ATokenThatIsBeingReadIsNotWaitedForOnceDisabled"),
    ("eas-stop-options-answer-goes-on", EC,
     "    if (IsStopped()) {\n        return;\n    }\n\n    // Move to next state\n",
     "    // Move to next state\n",
     "EasClientShutdownTest.AnswersThatComeAfterwardsMoveNothing"),
    ("eas-stop-foldersync-answer-goes-on", EC,
     "    m_foldersLoaded = true;\n    if (IsStopped()) {\n        return;\n    }\n", "    m_foldersLoaded = true;\n",
     "EasClientShutdownTest.AnswersThatComeAfterwardsMoveNothing"),
    ("eas-shutdown-account-saved-again", EC,
     "    if (m_state == State_Shutdown) {\n        // The account may just have been deleted",
     "    if (false) {\n        // The account may just have been deleted",
     "EasClientShutdownTest.AnswersThatComeAfterwardsMoveNothing"),
    ("eas-stop-queued-command-dropped", EC,
     "        command->Failure(MailError::CONNECTION_FAILED, \"Account is disabled\");\n", "",
     "EasClientShutdownTest.ACommandQueuedAfterwardsIsFailedNotDropped"),
    ("eas-shutdown-seed-taken", EC,
     "    if (m_state == State_Shutdown) {\n        MojLogInfo(m_log, \"Seed for %s ignored",
     "    if (false) {\n        MojLogInfo(m_log, \"Seed for %s ignored",
     "EasClientShutdownTest.NothingStartsAfterwards"),
    ("eas-stop-syncfolder-runs", EC,
     "    if (IsStopped()) {\n        MojLogInfo(m_log, \"SyncFolder ignored",
     "    if (false) {\n        MojLogInfo(m_log, \"SyncFolder ignored",
     "EasClientShutdownTest.NothingStartsAfterwards"),
    ("eas-disabled-seed-runs", EC,
     "    if (m_state == State_Disabled) {\n        // Not now. Enable() takes it up",
     "    if (false) {\n        // Not now. Enable() takes it up",
     "EasClientEnableTest.ASeedForADisabledAccountIsKeptForEnable"),
    ("eas-enable-forgets-the-kept-seed", EC,
     "    if (m_seedAccount.get()) {\n        // A token came while", "    if (false) {\n        // A token came while",
     "EasClientEnableTest.ASeedForADisabledAccountIsKeptForEnable"),
    ("eas-enable-does-not-sync", EC,
     "    // loaded if it has not been.\n    SyncAccount();\n", "    // loaded if it has not been.\n",
     "EasClientEnableTest.EnableSyncsAndPushStartsAgain"),
    ("eas-enable-starts-the-handshake-over", EC,
     "        SetState(State_GettingAccount);\n        SetAccount(m_account);\n    } else {",
     "        SetState(State_NeedsOptions);\n    } else {",
     "EasClientEnableTest.EnableGoesOnWithTheHandshakeWhereItWas"),
    ("eas-enable-leaves-an-idle-client-idle", EC,
     "            (m_state == State_NeedsAccountInfo || m_state == State_Idle)) {", "            false) {",
     "EasClientEnableTest.EnableOfAnIdleClientSyncsOnce"),
    ("eas-enable-loads-while-the-token-is-read", EC,
     "        if (!m_credentialsAccount.get() &&\n", "        if (\n",
     "EasClientEnableTest.EnableLeavesAClientThatIsAtWorkAlone"),
    ("eas-disabled-error-changes-state", EC,
     "    if (!IsStopped()) {\n        SetState(State_Error);\n    }", "    SetState(State_Error);",
     "EasClientEnableTest.AnErrorWhileDisabledLeavesItDisabled"),
    ("eas-shutdown-last-command-not-reported", EC,
     "            m_busDispatcher->ClientDrained(this);\n", "",
     "EasDispatcherClientTest.ARemovedClientIsKeptUntilItsCommandsAreBack"),
    # A seed without a token
    ("eas-creds-tokenless-account-in-use", EC,
     "    m_credentialsAccount = account;\n", "    m_credentialsAccount = account;\n    m_account = account;\n",
     "EasClientCredentialsTest.AnErrorWhileTheTokenIsReadSavesTheAccountThatHasOne"),
    ("eas-creds-failed-read-still-pending", EC,
     "        MojLogError(m_log, \"readCredentials failed: %d\", (int)errCode);\n        m_credentialsAccount.reset();\n",
     "        MojLogError(m_log, \"readCredentials failed: %d\", (int)errCode);\n",
     "EasClientCredentialsTest.AFailedReadIsAnAccountError"),
    ("eas-creds-unsent-read-still-pending", EC,
     "        MojLogError(m_log, \"readCredentials request failed to send: %s\", e.what());\n        m_credentialsAccount.reset();\n",
     "        MojLogError(m_log, \"readCredentials request failed to send: %s\", e.what());\n",
     "EasClientCredentialsTest.ARequestThatCannotBeSentIsAnAccountError"),
    # RemoveClient, close, accountDeleted, accountEnabled, createBridgeAccount
    ("eas-dispatcher-removed-client-not-kept", ED,
     "        m_retiredClients.push_back(client);\n", "",
     "EasDispatcherClientTest.ARemovedClientIsKeptUntilItsCommandsAreBack"),
    ("eas-dispatcher-removed-client-in-service", ED,
     "    client->Shutdown();\n    if (client->HasActiveCommands()) {", "    if (client->HasActiveCommands()) {",
     "EasDispatcherClientTest.ARemovedClientIsKeptUntilItsCommandsAreBack"),
    ("eas-dispatcher-client-freed-under-its-command", ED,
     "        m_reapSource = g_idle_add(&EasBusDispatcher::ReapCallback, this);", "        ReapRetiredClients();",
     "EasDispatcherClientTest.ARemovedClientIsKeptUntilItsCommandsAreBack"),
    ("eas-dispatcher-reap-takes-busy-clients", ED,
     "        if (m_retiredClients[i]->HasActiveCommands()) {", "        if (false) {",
     "AddressSanitizer: heap-use-after-free"),
    ("eas-dispatcher-close-waits-out-transfers", ED,
     "    for (ClientIter it = m_clients.begin(); it != m_clients.end(); ++it) {\n        it->second->Shutdown();\n    }\n",
     "    for (ClientIter it = m_clients.begin(); it != m_clients.end(); ++it) {\n        (void) it;\n    }\n",
     "EasDispatcherWireTest.ClosingTheServiceEndsAPingOnTheWire"),
    ("eas-dispatcher-closed-client-calls-dispatcher", ED,
     "        it->second->DetachDispatcher();\n", "",
     "AddressSanitizer: heap-use-after-free"),
    ("eas-dispatcher-deleted-account-keeps-client", ED,
     "    client->PurgeAccountData();\n    RemoveClient(accountId);\n",
     "    client->PurgeAccountData();\n    client->StopPing();\n",
     "EasDispatcherAccountTest.AccountDeletedRemovesTheAccountsDataAndStopsItsPush"),
    ("eas-dispatcher-bridge-no-id-is-success", ED,
     "    if (!GetStr(accountObj, \"_id\", idText)) {", "    if (false) {",
     "EasDispatcherBridgeTest.AnAnswerWithoutAnAccountIdStartsNoClient"),
    ("eas-dispatcher-enabled-false-ignored", ED,
     "            client->Disable();\n", "",
     "EasDispatcherAccountTest.ADisabledAccountNeitherPushesNorSyncs"),
    ("eas-dispatcher-enabled-true-ignored", ED,
     "            client->Enable();\n", "",
     "EasDispatcherAccountTest.AnAccountEnabledAgainSyncsAndPushes"),
    ("eas-dispatcher-enabled-any-value", ED,
     "enabled.type() == MojObject::TypeBool", "!enabled.undefined()",
     "EasDispatcherAccountTest.AccountEnabledWithoutAYesOrNoChangesNothing"),
    ("eas-fetch-base64-overflows-int", "eas/src/commands/FetchCommand.cpp",
     "    unsigned int accum = 0;", "    int accum = 0;",
     "runtime error: left shift"),
    # validateAccount
    ("eas-dispatcher-validate-403-is-no-login-error", ED,
     "    } else if (httpCode == 401 || httpCode == 403) {", "    } else if (httpCode == 401) {",
     "EasDispatcherValidateTest.ARejectedLoginIsABadPassword"),
    ("eas-dispatcher-validate-redirect-not-followed", ED,
     "            url = ctx.location;   // follow O365 regional redirect once\n            continue;",
     "            url = ctx.location;   // follow O365 regional redirect once",
     "EasDispatcherValidateTest.ARedirectToTheMailboxServerIsFollowedOnce"),
    # The sync frequency of the account record: push, an interval, manual
    ("eas-push-is-zero", EAH,
     "bool IsPush() const { return m_syncFrequency < 0; }", "bool IsPush() const { return m_syncFrequency == 0; }",
     "EasClientScheduleTest.AManualAccountNeitherPushesNorIsScheduled"),
    ("eas-interval-not-scheduled", EC,
     "        SendRequest(m_scheduleSlot, kActivityManager, \"create\", payload);\n", "",
     "EasClientScheduleTest.AnAccountOnAnIntervalIsSyncedByAnActivity"),
    ("eas-schedule-not-cancelled", EC,
     "        CancelActivity(m_cancelScheduleSlot, ScheduledSyncName(m_accountIdString));\n        return;",
     "        return;",
     "EasClientScheduleTest.APushAccountHasNoSchedule"),
    ("eas-schedule-told-every-time", EC,
     "    if (minutes == m_scheduledSyncMins) {\n        return;\n    }\n", "",
     "EasClientScheduleTest.TheActivityManagerIsToldOnceForASetting"),
    ("eas-refused-schedule-not-retried", EC,
     "m_accountIdString.c_str(), (int)errCode);\n        m_scheduledSyncMins = kScheduleUnknown;",
     "m_accountIdString.c_str(), (int)errCode);",
     "EasClientScheduleTest.AScheduleThatWasRefusedIsAskedForAgain"),
    ("eas-interval-not-rounded-up", EC,
     "        if (minutes <= kSmartIntervals[i].minutes) {", "        if (minutes < kSmartIntervals[i].minutes) {",
     "EasClientScheduleTest.AnIntervalIsOneTheActivityManagerHas"),
    ("eas-scheduled-sync-not-given-back", EC,
     "        SendRequest(m_completeActivitySlot, kActivityManager, \"complete\", payload);\n", "",
     "EasClientScheduleTest.TheScheduledSyncsActivityIsGivenBackToComeAgain"),
    ("eas-scheduled-sync-not-restarted", EC,
     "        err = payload.putBool(\"restart\", true);", "        err = payload.putBool(\"restart\", false);",
     "EasClientScheduleTest.TheScheduledSyncsActivityIsGivenBackToComeAgain"),
    ("eas-watch-from-rev-zero", EC,
     "trigger.where(\"EasConfigRev\", MojDbQuery::OpGreaterThan, rev);",
     "trigger.where(\"EasConfigRev\", MojDbQuery::OpGreaterThan, (MojInt64)0);",
     "EasClientScheduleTest.TheSettingsOfTheRecordAreWatched"),
    ("eas-changed-frequency-not-taken", EC,
     "    m_account->SetSyncFrequency(stored.GetSyncFrequency());\n", "",
     "EasClientScheduleTest.AnotherIntervalReplacesTheSchedule"),
    ("eas-push-goes-on-after-setting", EC,
     "        // No push (any more): a Ping that is out is ended.\n        StopPing();",
     "        // No push (any more): a Ping that is out is ended.",
     "EasClientScheduleTest.ASettingFromPushToAnIntervalEndsPushAndSchedules"),
    ("eas-push-not-started-by-setting", EC,
     "        } else if (m_account->IsPush() && !wasPush) {\n            StartPing();",
     "        } else if (m_account->IsPush() && !wasPush) {",
     "EasClientScheduleTest.ASettingFromAnIntervalToPushStartsPushAndEndsTheSchedule"),
    ("eas-changed-window-not-synced", EC,
     "        if (windowChanged) {", "        if (false) {",
     "EasClientScheduleTest.AChangedSyncWindowSyncsTheAccount"),
    ("eas-disabled-account-scheduled", EC,
     "    if (IsStopped()) {\n        // Disabled: the settings are kept",
     "    if (false) {\n        // Disabled: the settings are kept",
     "EasClientScheduleTest.ADisabledAccountTakesTheSettingAndGoesByItWhenEnabled"),
    ("eas-cold-settings-change-dropped", EC,
     "        // as for any other request, and SetAccount() goes by its settings.\n        CheckQueue();",
     "        // as for any other request, and SetAccount() goes by its settings.",
     "EasClientScheduleTest.AChangeReachingAClientWithoutItsAccountLoadsIt"),
    ("eas-settings-slot-connected-twice", EC,
     "    m_preferencesSlot.cancel();\n    MojErr err = m_dbInterface->GetAccount(m_preferencesSlot, m_accountId);",
     "    MojErr err = m_dbInterface->GetAccount(m_preferencesSlot, m_accountId);",
     "EasClientScheduleTest.ASecondChangeBeforeTheFirstIsReadReplacesIt"),
    ("eas-deleted-account-keeps-its-watch", EC,
     "    CancelActivity(m_cancelPrefsWatchSlot, PreferencesWatchName(m_accountIdString));\n"
     "    m_scheduledSyncMins = 0;",
     "    m_scheduledSyncMins = 0;",
     "EasClientScheduleTest.ADeletedAccountLosesItsActivities"),
    ("eas-halt-waits-for-activity-manager", EC,
     "    m_scheduleSlot.cancel();\n    m_cancelScheduleSlot.cancel();\n    m_prefsWatchSlot.cancel();\n", "",
     "EasClientScheduleTest.AClientTakenDownWaitsForNoAnswerOfTheActivityManager"),
    # The account record is the app's too
    ("eas-account-put-whole", DBI,
     "    if (accountObj.get(\"_id\", id)) {\n        return m_dbClient.merge(slot, &accountObj, &accountObj + 1);\n"
     "    }\n", "",
     "DatabaseInterfaceTest.AnAccountThatHasItsRecordIsMergedIntoIt"),
    ("eas-save-writes-sync-settings", "eas/src/data/EasAccount.cpp",
     "    if (!update) {\n        err = obj.putInt(\"syncFrequencyMins\", m_syncFrequency);",
     "    if (true) {\n        err = obj.putInt(\"syncFrequencyMins\", m_syncFrequency);",
     "EasClientScheduleTest.ASaveKeepsWhatAccountSettingsWrote"),
    ("eas-new-account-is-manual", "eas/src/data/EasAccount.cpp",
     "    , m_syncFrequency(SYNC_PUSH)", "    , m_syncFrequency(SYNC_MANUAL)",
     "EasClientScheduleTest.ANewRecordStartsAsPush"),
    ("eas-dispatcher-activity-id-any-type", ED,
     " && activityId.type() == MojObject::TypeInt", "",
     "EasDispatcherSyncTest.AScheduledSyncAccountSyncsAndGivesItsActivityBack"),
    ("eas-dispatcher-scheduled-sync-kept", ED,
     "        client->ScheduledSyncStarted(activityId.intValue());\n", "",
     "EasDispatcherSyncTest.AScheduledSyncAccountSyncsAndGivesItsActivityBack"),
    ("eas-log-levels-not-applied", "eas/src/EasServiceApp.cpp",
     "    if (conf.contains(_T(\"log\"))) {", "    if (false) {",
     "EasServiceAppTest.TheLogLevelsOfTheServiceFileAreApplied"),
    ("eas-log-levels-reset-without-a-log-section", "eas/src/EasServiceApp.cpp",
     "    if (conf.contains(_T(\"log\"))) {", "    if (true) {",
     "EasServiceAppTest.TheLogLevelsOfTheServiceFileAreApplied"),
    ("eas-dispatcher-settings-change-ignored", ED,
     "    GetOrCreateClient(accountId)->PreferencesChanged();", "    GetOrCreateClient(accountId);",
     "EasDispatcherSyncTest.AccountPreferencesChangedReadsTheSettingsAndGoesByThem"),
]

TREE = os.path.join(opts.work, "src")
BUILD = os.path.join(opts.work, "build")


def sh(script, *args, **kw):
    # lib.sh from the copy, so the build is of the copy
    return subprocess.run(["sh", "-c", '. "$0/tests/hardening/lib.sh"; ' + script, TREE] + list(args),
                          capture_output=True, text=True, **kw)


def affected(path):
    """The components a change to this file can reach, in build order."""
    c = path.split("/", 1)[0]
    if c not in COMPONENTS:
        raise SystemExit("FAIL %s is in no component" % path)
    return COMPONENTS if c == "common" else (c,)


def build(components=COMPONENTS):
    r = sh('moj_env "$1"; SRC=$0; COMPONENTS=$4; moj_host_runtimes "$2"; '
           'moj_build "$3" gcc address,undefined - "$2"',
           opts.workdir, os.path.join(opts.work, "hostrt"), BUILD,
           " ".join(c for c in COMPONENTS if c in components))
    return r.returncode == 0, r.stdout + r.stderr


def run_tests(components=COMPONENTS):
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=1:abort_on_error=1:fast_unwind_on_malloc=0",
               UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1", G_SLICE="always-malloc",
               DEBUGINFOD_URLS="")
    out, failed = "", False
    for c in components:
        try:
            r = subprocess.run([os.path.join(BUILD, c, BINARY[c])], cwd=os.path.join(BUILD, c),
                               capture_output=True, text=True, env=env, timeout=120)
            out += r.stdout + r.stderr
            failed = failed or r.returncode != 0
        except subprocess.TimeoutExpired:
            out += "timeout: %s did not finish\n" % c
            failed = True
    return failed, out


shutil.rmtree(TREE, ignore_errors=True)
shutil.copytree(SRC, TREE, ignore=shutil.ignore_patterns(".git"))
ok, out = build()
if not ok:
    print("FAIL the unmutated tree does not build:\n" + out[-3000:])
    sys.exit(1)
failed, out = run_tests()
if failed:
    print("FAIL the unmutated tree does not pass:\n" + out[-3000:])
    sys.exit(1)
print("ok   unmutated tree passes")

fail = False
stale = ()  # the components whose build still holds the mutant before this one
for name, path, old, new, catcher in MUTANTS:
    p = os.path.join(TREE, path)
    original = open(p).read()
    if original.count(old) != 1:
        print("FAIL %-36s mutation does not apply (%d matches)" % (name, original.count(old)))
        fail = True
        continue
    open(p, "w").write(original.replace(old, new))
    reach = affected(path)
    try:
        ok, out = build(set(reach) | set(stale))
        stale = reach
        if not ok:
            print("FAIL %-36s does not build:\n%s" % (name, out[-2000:]))
            fail = True
            continue
        failed, out = run_tests(reach)
        if not failed:
            print("FAIL %-36s survived: no test failed" % name)
            fail = True
        elif catcher not in out:
            print("ok   %-36s killed, but not by %s" % (name, catcher))
        else:
            print("ok   %-36s killed by %s" % (name, catcher))
    finally:
        open(p, "w").write(original)

# The last mutant's build has to go before the tree is used again, and what
# is left has to be the tree that passed at the start
ok, _ = build()
failed, out = run_tests() if ok else (True, "")
if failed:
    print("FAIL the tree does not pass after the last mutant was taken out:\n" + out[-3000:])
sys.exit(1 if fail or not ok or failed else 0)
