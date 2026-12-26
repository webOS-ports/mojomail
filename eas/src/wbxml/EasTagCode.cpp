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

#include "wbxml/EasTagCode.h"
#include <cstdio>

namespace EasTagCode {

// Tag name lookup table
// Format matches binary: "CodePage_TagName"
const char* GetTagName(EasTag id)
{
    unsigned char codePage = GetCodePage(id);
    unsigned char tag = GetTagNumber(id);

    // Static buffer for unknown tags
    static char unknownBuf[32];

    switch (codePage) {
        case CodePage_AirSync:
            switch (tag) {
                case 0x05: return "AirSync_Sync";
                case 0x06: return "AirSync_Collections";
                case 0x07: return "AirSync_Collection";
                case 0x08: return "AirSync_Class";
                case 0x09: return "AirSync_SyncKey";
                case 0x0A: return "AirSync_CollectionId";
                case 0x0B: return "AirSync_Status";
                case 0x0C: return "AirSync_Add";
                case 0x0D: return "AirSync_Change";
                case 0x0E: return "AirSync_Delete";
                case 0x0F: return "AirSync_Fetch";
                case 0x10: return "AirSync_Options";
                case 0x11: return "AirSync_FilterType";
                case 0x12: return "AirSync_Truncation";
                case 0x13: return "AirSync_RTFTruncation";
                case 0x14: return "AirSync_Conflict";
                case 0x15: return "AirSync_Responses";
                case 0x16: return "AirSync_ApplicationData";
                case 0x17: return "AirSync_GetChanges";
                case 0x18: return "AirSync_MoreAvailable";
                case 0x19: return "AirSync_WindowSize";
                case 0x1A: return "AirSync_Commands";
                case 0x1B: return "AirSync_ServerId";
                case 0x1C: return "AirSync_ClientId";
                case 0x1D: return "AirSync_Supported";
                case 0x1E: return "AirSync_SoftDelete";
                case 0x1F: return "AirSync_MIMESupport";
                case 0x20: return "AirSync_MIMETruncation";
                case 0x21: return "AirSync_Wait";
                case 0x22: return "AirSync_Limit";
                case 0x23: return "AirSync_Partial";
            }
            break;

        case CodePage_FolderHierarchy:
            switch (tag) {
                case 0x05: return "FolderHierarchy_Folders";
                case 0x06: return "FolderHierarchy_Folder";
                case 0x07: return "FolderHierarchy_DisplayName";
                case 0x08: return "FolderHierarchy_ServerId";
                case 0x09: return "FolderHierarchy_ParentId";
                case 0x0A: return "FolderHierarchy_Type";
                case 0x0B: return "FolderHierarchy_Response";
                case 0x0C: return "FolderHierarchy_Status";
                case 0x0D: return "FolderHierarchy_ContentClass";
                case 0x0E: return "FolderHierarchy_Changes";
                case 0x0F: return "FolderHierarchy_Add";
                case 0x10: return "FolderHierarchy_Delete";
                case 0x11: return "FolderHierarchy_Update";
                case 0x12: return "FolderHierarchy_SyncKey";
                case 0x13: return "FolderHierarchy_FolderCreate";
                case 0x14: return "FolderHierarchy_FolderDelete";
                case 0x15: return "FolderHierarchy_FolderUpdate";
                case 0x16: return "FolderHierarchy_FolderSync";
                case 0x17: return "FolderHierarchy_Count";
            }
            break;

        case CodePage_Ping:
            switch (tag) {
                case 0x05: return "Ping_Ping";
                case 0x06: return "Ping_AutdState";
                case 0x07: return "Ping_Status";
                case 0x08: return "Ping_HeartbeatInterval";
                case 0x09: return "Ping_Folders";
                case 0x0A: return "Ping_Folder";
                case 0x0B: return "Ping_Id";
                case 0x0C: return "Ping_Class";
                case 0x0D: return "Ping_MaxFolders";
            }
            break;

        case CodePage_Provision:
            switch (tag) {
                case 0x05: return "Provision_Provision";
                case 0x06: return "Provision_Policies";
                case 0x07: return "Provision_Policy";
                case 0x08: return "Provision_PolicyType";
                case 0x09: return "Provision_PolicyKey";
                case 0x0A: return "Provision_Data";
                case 0x0B: return "Provision_Status";
                case 0x0C: return "Provision_RemoteWipe";
                case 0x0D: return "Provision_EASProvisionDoc";
                case 0x0E: return "Provision_DevicePasswordEnabled";
                case 0x0F: return "Provision_AlphanumericDevicePasswordRequired";
                case 0x13: return "Provision_MinDevicePasswordLength";
                case 0x14: return "Provision_MaxInactivityTimeDeviceLock";
                case 0x15: return "Provision_MaxDevicePasswordFailedAttempts";
                case 0x18: return "Provision_AttachmentsEnabled";
                case 0x1D: return "Provision_MaxAttachmentSize";
                case 0x1F: return "Provision_AllowSimpleDevicePassword";
                case 0x20: return "Provision_DevicePasswordExpiration";
                case 0x21: return "Provision_DevicePasswordHistory";
                case 0x22: return "Provision_AllowStorageCard";
                case 0x23: return "Provision_AllowCamera";
                case 0x24: return "Provision_RequireDeviceEncryption";
                case 0x28: return "Provision_AllowBrowser";
                case 0x2D: return "Provision_AllowWiFi";
                case 0x30: return "Provision_AllowBluetooth";
            }
            break;

        case CodePage_Email:
            switch (tag) {
                case 0x05: return "Email_Attachment";
                case 0x06: return "Email_Attachments";
                case 0x0F: return "Email_DateReceived";
                case 0x11: return "Email_DisplayTo";
                case 0x12: return "Email_Importance";
                case 0x13: return "Email_MessageClass";
                case 0x14: return "Email_Subject";
                case 0x15: return "Email_Read";
                case 0x16: return "Email_To";
                case 0x17: return "Email_CC";
                case 0x18: return "Email_From";
                case 0x19: return "Email_ReplyTo";
                case 0x22: return "Email_MeetingRequest";
                case 0x34: return "Email_GlobalObjId";
                case 0x35: return "Email_ThreadTopic";
                case 0x39: return "Email_InternetCPID";
                case 0x3A: return "Email_Flag";
                case 0x3C: return "Email_ContentClass";
                case 0x3E: return "Email_CompleteTime";
            }
            break;

        case CodePage_AirSyncBase:
            switch (tag) {
                case 0x05: return "AirSyncBase_BodyPreference";
                case 0x06: return "AirSyncBase_Type";
                case 0x07: return "AirSyncBase_TruncationSize";
                case 0x08: return "AirSyncBase_AllOrNone";
                case 0x0A: return "AirSyncBase_Body";
                case 0x0B: return "AirSyncBase_Data";
                case 0x0C: return "AirSyncBase_EstimatedDataSize";
                case 0x0D: return "AirSyncBase_Truncated";
                case 0x0E: return "AirSyncBase_Attachments";
                case 0x0F: return "AirSyncBase_Attachment";
                case 0x10: return "AirSyncBase_DisplayName";
                case 0x11: return "AirSyncBase_FileReference";
                case 0x12: return "AirSyncBase_Method";
                case 0x13: return "AirSyncBase_ContentId";
                case 0x15: return "AirSyncBase_IsInline";
                case 0x16: return "AirSyncBase_NativeBodyType";
                case 0x17: return "AirSyncBase_ContentType";
            }
            break;

        case CodePage_Move:
            switch (tag) {
                case 0x05: return "Move_MoveItems";
                case 0x06: return "Move_Move";
                case 0x07: return "Move_SrcMsgId";
                case 0x08: return "Move_SrcFldId";
                case 0x09: return "Move_DstFldId";
                case 0x0A: return "Move_Response";
                case 0x0B: return "Move_Status";
                case 0x0C: return "Move_DstMsgId";
            }
            break;

        case CodePage_MeetingResponse:
            switch (tag) {
                case 0x05: return "MeetingResponse_CalendarId";
                case 0x06: return "MeetingResponse_CollectionId";
                case 0x07: return "MeetingResponse_MeetingResponse";
                case 0x08: return "MeetingResponse_RequestId";
                case 0x09: return "MeetingResponse_Request";
                case 0x0A: return "MeetingResponse_Result";
                case 0x0B: return "MeetingResponse_Status";
                case 0x0C: return "MeetingResponse_UserResponse";
                case 0x0E: return "MeetingResponse_InstanceId";
            }
            break;

        case CodePage_ComposeMail:
            switch (tag) {
                case 0x05: return "ComposeMail_SendMail";
                case 0x06: return "ComposeMail_SmartForward";
                case 0x07: return "ComposeMail_SmartReply";
                case 0x08: return "ComposeMail_SaveInSentItems";
                case 0x09: return "ComposeMail_ReplaceMime";
                case 0x0B: return "ComposeMail_Source";
                case 0x0C: return "ComposeMail_FolderId";
                case 0x0D: return "ComposeMail_ItemId";
                case 0x0E: return "ComposeMail_LongId";
                case 0x0F: return "ComposeMail_InstanceId";
                case 0x10: return "ComposeMail_Mime";
                case 0x11: return "ComposeMail_ClientId";
                case 0x12: return "ComposeMail_Status";
                case 0x13: return "ComposeMail_AccountId";
            }
            break;

        case CodePage_Search:
            switch (tag) {
                case 0x05: return "Search_Search";
                case 0x06: return "Search_Stores";
                case 0x07: return "Search_Store";
                case 0x08: return "Search_Name";
                case 0x09: return "Search_Query";
                case 0x0A: return "Search_Options";
                case 0x0B: return "Search_Range";
                case 0x0C: return "Search_Status";
                case 0x0D: return "Search_Response";
                case 0x0E: return "Search_Result";
                case 0x0F: return "Search_Properties";
                case 0x10: return "Search_Total";
            }
            break;

        case CodePage_GAL:
            switch (tag) {
                case 0x05: return "GAL_DisplayName";
                case 0x06: return "GAL_Phone";
                case 0x07: return "GAL_Office";
                case 0x08: return "GAL_Title";
                case 0x09: return "GAL_Company";
                case 0x0A: return "GAL_Alias";
                case 0x0B: return "GAL_FirstName";
                case 0x0C: return "GAL_LastName";
                case 0x0D: return "GAL_HomePhone";
                case 0x0E: return "GAL_MobilePhone";
                case 0x0F: return "GAL_EmailAddress";
                case 0x10: return "GAL_Picture";
                case 0x11: return "GAL_Status";
                case 0x12: return "GAL_Data";
            }
            break;

        case CodePage_Calendar:
            switch (tag) {
                case 0x05: return "Calendar_TimeZone";
                case 0x06: return "Calendar_AllDayEvent";
                case 0x07: return "Calendar_Attendees";
                case 0x08: return "Calendar_Attendee";
                case 0x09: return "Calendar_AttendeeEmail";
                case 0x0A: return "Calendar_AttendeeName";
                case 0x0B: return "Calendar_Body";
                case 0x0D: return "Calendar_BusyStatus";
                case 0x0E: return "Calendar_Categories";
                case 0x0F: return "Calendar_Category";
                case 0x11: return "Calendar_DtStamp";
                case 0x12: return "Calendar_EndTime";
                case 0x13: return "Calendar_Exception";
                case 0x14: return "Calendar_Exceptions";
                case 0x15: return "Calendar_ExceptionIsDeleted";
                case 0x16: return "Calendar_ExceptionStartTime";
                case 0x17: return "Calendar_Location";
                case 0x18: return "Calendar_MeetingStatus";
                case 0x19: return "Calendar_OrganizerEmail";
                case 0x1A: return "Calendar_OrganizerName";
                case 0x1B: return "Calendar_Recurrence";
                case 0x1C: return "Calendar_RecurrenceType";
                case 0x1D: return "Calendar_RecurrenceUntil";
                case 0x1E: return "Calendar_RecurrenceOccurrences";
                case 0x1F: return "Calendar_RecurrenceInterval";
                case 0x20: return "Calendar_RecurrenceDayOfWeek";
                case 0x21: return "Calendar_RecurrenceDayOfMonth";
                case 0x22: return "Calendar_RecurrenceWeekOfMonth";
                case 0x23: return "Calendar_RecurrenceMonthOfYear";
                case 0x24: return "Calendar_Reminder";
                case 0x25: return "Calendar_Sensitivity";
                case 0x26: return "Calendar_Subject";
                case 0x27: return "Calendar_StartTime";
                case 0x28: return "Calendar_UID";
                case 0x29: return "Calendar_AttendeeStatus";
                case 0x2A: return "Calendar_AttendeeType";
            }
            break;

        case CodePage_Contacts:
            switch (tag) {
                case 0x05: return "Contacts_Anniversary";
                case 0x06: return "Contacts_AssistantName";
                case 0x07: return "Contacts_AssistantPhoneNumber";
                case 0x08: return "Contacts_Birthday";
                case 0x09: return "Contacts_Body";
                case 0x0C: return "Contacts_Business2PhoneNumber";
                case 0x0D: return "Contacts_BusinessCity";
                case 0x0E: return "Contacts_BusinessCountry";
                case 0x0F: return "Contacts_BusinessPostalCode";
                case 0x10: return "Contacts_BusinessState";
                case 0x11: return "Contacts_BusinessStreet";
                case 0x12: return "Contacts_BusinessFaxNumber";
                case 0x13: return "Contacts_BusinessPhoneNumber";
                case 0x14: return "Contacts_CarPhoneNumber";
                case 0x15: return "Contacts_Categories";
                case 0x16: return "Contacts_Category";
                case 0x17: return "Contacts_Children";
                case 0x18: return "Contacts_Child";
                case 0x19: return "Contacts_CompanyName";
                case 0x1A: return "Contacts_Department";
                case 0x1B: return "Contacts_Email1Address";
                case 0x1C: return "Contacts_Email2Address";
                case 0x1D: return "Contacts_Email3Address";
                case 0x1E: return "Contacts_FileAs";
                case 0x1F: return "Contacts_FirstName";
                case 0x20: return "Contacts_Home2PhoneNumber";
                case 0x21: return "Contacts_HomeCity";
                case 0x22: return "Contacts_HomeCountry";
                case 0x23: return "Contacts_HomePostalCode";
                case 0x24: return "Contacts_HomeState";
                case 0x25: return "Contacts_HomeStreet";
                case 0x26: return "Contacts_HomeFaxNumber";
                case 0x27: return "Contacts_HomePhoneNumber";
                case 0x28: return "Contacts_JobTitle";
                case 0x29: return "Contacts_LastName";
                case 0x2A: return "Contacts_MiddleName";
                case 0x2B: return "Contacts_MobilePhoneNumber";
                case 0x2C: return "Contacts_OfficeLocation";
                case 0x2D: return "Contacts_OtherCity";
                case 0x2E: return "Contacts_OtherCountry";
                case 0x2F: return "Contacts_OtherPostalCode";
                case 0x30: return "Contacts_OtherState";
                case 0x31: return "Contacts_OtherStreet";
                case 0x32: return "Contacts_PagerNumber";
                case 0x33: return "Contacts_RadioPhoneNumber";
                case 0x34: return "Contacts_Spouse";
                case 0x35: return "Contacts_Suffix";
                case 0x36: return "Contacts_Title";
                case 0x37: return "Contacts_WebPage";
                case 0x38: return "Contacts_YomiCompanyName";
                case 0x39: return "Contacts_YomiFirstName";
                case 0x3A: return "Contacts_YomiLastName";
                case 0x3C: return "Contacts_Picture";
            }
            break;

        case CodePage_Contacts2:
            switch (tag) {
                case 0x05: return "Contacts2_CustomerId";
                case 0x06: return "Contacts2_GovernmentId";
                case 0x07: return "Contacts2_IMAddress";
                case 0x08: return "Contacts2_IMAddress2";
                case 0x09: return "Contacts2_IMAddress3";
                case 0x0A: return "Contacts2_ManagerName";
                case 0x0B: return "Contacts2_CompanyMainPhone";
                case 0x0C: return "Contacts2_AccountName";
                case 0x0D: return "Contacts2_NickName";
                case 0x0E: return "Contacts2_MMS";
            }
            break;

        case CodePage_Tasks:
            switch (tag) {
                case 0x05: return "Tasks_Body";
                case 0x08: return "Tasks_Categories";
                case 0x09: return "Tasks_Category";
                case 0x0A: return "Tasks_Complete";
                case 0x0B: return "Tasks_DateCompleted";
                case 0x0C: return "Tasks_DueDate";
                case 0x0D: return "Tasks_UtcDueDate";
                case 0x0E: return "Tasks_Importance";
                case 0x1B: return "Tasks_ReminderSet";
                case 0x1C: return "Tasks_ReminderTime";
                case 0x1D: return "Tasks_Sensitivity";
                case 0x1E: return "Tasks_StartDate";
                case 0x1F: return "Tasks_UtcStartDate";
                case 0x20: return "Tasks_Subject";
            }
            break;
    }

    // Unknown tag
    snprintf(unknownBuf, sizeof(unknownBuf), "Unknown_%02X_%02X", codePage, tag);
    return unknownBuf;
}

} // namespace EasTagCode
