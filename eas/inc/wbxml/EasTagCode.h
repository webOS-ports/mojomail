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

#ifndef EASTAGCODE_H_
#define EASTAGCODE_H_

#include <string>

/**
 * EasTagCode - WBXML tag codes for EAS protocol
 *
 * Tags are represented as 16-bit values combining code page and tag number.
 * Format: (codePage << 8) | tagNumber
 *
 * This matches the original binary's implementation at EasTagCode::BuildId()
 */
namespace EasTagCode {

    // Tag type (16-bit: high byte = code page, low byte = tag)
    typedef unsigned short EasTag;

    // Build a tag ID from code page and tag number
    inline EasTag BuildId(unsigned char codePage, unsigned char tag) {
        return (static_cast<EasTag>(codePage) << 8) | tag;
    }

    // Parse a tag ID into code page and tag number
    inline void ParseId(EasTag id, unsigned char& codePage, unsigned char& tag) {
        codePage = static_cast<unsigned char>(id >> 8);
        tag = static_cast<unsigned char>(id & 0xFF);
    }

    // Get code page from tag ID
    inline unsigned char GetCodePage(EasTag id) {
        return static_cast<unsigned char>(id >> 8);
    }

    // Get tag number from tag ID
    inline unsigned char GetTagNumber(EasTag id) {
        return static_cast<unsigned char>(id & 0xFF);
    }

    // Get tag name for debugging
    const char* GetTagName(EasTag id);

    // ========================================================================
    // Code Pages
    // ========================================================================

    const unsigned char CodePage_AirSync         = 0x00;
    const unsigned char CodePage_Contacts        = 0x01;
    const unsigned char CodePage_Email           = 0x02;
    const unsigned char CodePage_Calendar        = 0x04;
    const unsigned char CodePage_Move            = 0x05;
    const unsigned char CodePage_ItemEstimate    = 0x06;
    const unsigned char CodePage_FolderHierarchy = 0x07;
    const unsigned char CodePage_MeetingResponse = 0x08;
    const unsigned char CodePage_Tasks           = 0x09;
    const unsigned char CodePage_ResolveRecipients = 0x0A;
    const unsigned char CodePage_ValidateCert    = 0x0B;
    const unsigned char CodePage_Contacts2       = 0x0C;
    const unsigned char CodePage_Ping            = 0x0D;
    const unsigned char CodePage_Provision       = 0x0E;
    const unsigned char CodePage_Search          = 0x0F;
    const unsigned char CodePage_GAL             = 0x10;
    const unsigned char CodePage_AirSyncBase     = 0x11;
    const unsigned char CodePage_Settings        = 0x12;
    const unsigned char CodePage_DocumentLibrary = 0x13;
    const unsigned char CodePage_ItemOperations  = 0x14;
    const unsigned char CodePage_ComposeMail     = 0x15;
    const unsigned char CodePage_Email2          = 0x16;
    const unsigned char CodePage_Notes           = 0x17;
    const unsigned char CodePage_RightsManagement = 0x18;  // EAS 14.1+
    const unsigned char CodePage_Find            = 0x19;   // EAS 16.0+

    // ========================================================================
    // AirSync Tags (Code Page 0x00)
    // Using enum for compile-time constants usable in switch statements
    // ========================================================================

    // Token values from [MS-ASWBXML] v20250520, code page 0 (AirSync). The old
    // table numbered these sequentially from 0x05, which was wrong for every tag
    // after Sync (e.g. Status is 0x0E not 0x0B) — Sync requests were malformed
    // (server returned AirSync Status 4) and responses mis-parsed.
    enum {
        AirSync_Sync           = 0x0005,
        AirSync_Responses      = 0x0006,
        AirSync_Add            = 0x0007,
        AirSync_Change         = 0x0008,
        AirSync_Delete         = 0x0009,
        AirSync_Fetch          = 0x000A,
        AirSync_SyncKey        = 0x000B,
        AirSync_ClientId       = 0x000C,
        AirSync_ServerId       = 0x000D,
        AirSync_Status         = 0x000E,
        AirSync_Collection     = 0x000F,
        AirSync_Class          = 0x0010,
        AirSync_CollectionId   = 0x0012,
        AirSync_GetChanges     = 0x0013,
        AirSync_MoreAvailable  = 0x0014,
        AirSync_WindowSize     = 0x0015,
        AirSync_Commands       = 0x0016,
        AirSync_Options        = 0x0017,
        AirSync_FilterType     = 0x0018,
        AirSync_Truncation     = 0x0019,  // 2.5 only
        AirSync_RTFTruncation  = 0x001A,  // 2.5 only
        AirSync_Conflict       = 0x001B,
        AirSync_Collections    = 0x001C,
        AirSync_ApplicationData = 0x001D,
        AirSync_DeletesAsMoves = 0x001E,
        AirSync_Supported      = 0x0020,
        AirSync_SoftDelete     = 0x0021,
        AirSync_MIMESupport    = 0x0022,
        AirSync_MIMETruncation = 0x0023,
        AirSync_Wait           = 0x0024,
        AirSync_Limit          = 0x0025,
        AirSync_Partial        = 0x0026
    };

    // ========================================================================
    // FolderHierarchy Tags (Code Page 0x07)
    // ========================================================================

    enum {
        FolderHierarchy_Folders      = 0x0705,
        FolderHierarchy_Folder       = 0x0706,
        FolderHierarchy_DisplayName  = 0x0707,
        FolderHierarchy_ServerId     = 0x0708,
        FolderHierarchy_ParentId     = 0x0709,
        FolderHierarchy_Type         = 0x070A,
        FolderHierarchy_Response     = 0x070B,
        FolderHierarchy_Status       = 0x070C,
        FolderHierarchy_ContentClass = 0x070D,
        FolderHierarchy_Changes      = 0x070E,
        FolderHierarchy_Add          = 0x070F,
        FolderHierarchy_Delete       = 0x0710,
        FolderHierarchy_Update       = 0x0711,
        FolderHierarchy_SyncKey      = 0x0712,
        FolderHierarchy_FolderCreate = 0x0713,
        FolderHierarchy_FolderDelete = 0x0714,
        FolderHierarchy_FolderUpdate = 0x0715,
        FolderHierarchy_FolderSync   = 0x0716,
        FolderHierarchy_Count        = 0x0717
    };

    // ========================================================================
    // Ping Tags (Code Page 0x0D)
    // ========================================================================

    enum {
        Ping_Ping              = 0x0D05,
        Ping_AutdState         = 0x0D06,
        Ping_Status            = 0x0D07,
        Ping_HeartbeatInterval = 0x0D08,
        Ping_Folders           = 0x0D09,
        Ping_Folder            = 0x0D0A,
        Ping_Id                = 0x0D0B,
        Ping_Class             = 0x0D0C,
        Ping_MaxFolders        = 0x0D0D
    };

    // ========================================================================
    // Provision Tags (Code Page 0x0E)
    // ========================================================================

    enum {
        Provision_Provision    = 0x0E05,
        Provision_Policies     = 0x0E06,
        Provision_Policy       = 0x0E07,
        Provision_PolicyType   = 0x0E08,
        Provision_PolicyKey    = 0x0E09,
        Provision_Data         = 0x0E0A,
        Provision_Status       = 0x0E0B,
        Provision_RemoteWipe   = 0x0E0C,
        Provision_EASProvisionDoc = 0x0E0D,
        Provision_DevicePasswordEnabled = 0x0E0E,
        Provision_AlphanumericDevicePasswordRequired = 0x0E0F,
        Provision_MinDevicePasswordLength = 0x0E13,
        Provision_MaxInactivityTimeDeviceLock = 0x0E14,
        Provision_MaxDevicePasswordFailedAttempts = 0x0E15,
        Provision_AttachmentsEnabled = 0x0E18,
        Provision_MaxAttachmentSize = 0x0E1D,
        Provision_AllowSimpleDevicePassword = 0x0E1F,
        Provision_DevicePasswordExpiration = 0x0E20,
        Provision_DevicePasswordHistory = 0x0E21,
        Provision_AllowStorageCard = 0x0E22,
        Provision_AllowCamera  = 0x0E23,
        Provision_RequireDeviceEncryption = 0x0E24,
        Provision_AllowBrowser = 0x0E28,
        Provision_AllowWiFi    = 0x0E2D,
        Provision_AllowBluetooth = 0x0E30
    };

    // ========================================================================
    // Settings Tags (Code Page 0x12) - DeviceInformation subset
    // (token values from [MS-ASWBXML] v20250520, code page 18)
    // ========================================================================

    enum {
        Settings_Settings          = 0x1205,
        Settings_Status            = 0x1206,
        Settings_Get               = 0x1207,
        Settings_Set               = 0x1208,
        Settings_DeviceInformation = 0x1216,
        Settings_Model             = 0x1217,
        Settings_IMEI              = 0x1218,
        Settings_FriendlyName      = 0x1219,
        Settings_OS                = 0x121A,
        Settings_OSLanguage        = 0x121B,
        Settings_PhoneNumber       = 0x121C,
        Settings_UserAgent         = 0x1220,
        Settings_MobileOperator    = 0x1222
    };

    // ========================================================================
    // AirSyncBase Tags (Code Page 0x11)
    // ========================================================================

    enum {
        AirSyncBase_BodyPreference = 0x1105,
        AirSyncBase_Type       = 0x1106,
        AirSyncBase_TruncationSize = 0x1107,
        AirSyncBase_AllOrNone  = 0x1108,
        AirSyncBase_Body       = 0x110A,
        AirSyncBase_Data       = 0x110B,
        AirSyncBase_EstimatedDataSize = 0x110C,
        AirSyncBase_Truncated  = 0x110D,
        AirSyncBase_Attachments = 0x110E,
        AirSyncBase_Attachment = 0x110F,
        AirSyncBase_DisplayName = 0x1110,
        AirSyncBase_FileReference = 0x1111,
        AirSyncBase_Method     = 0x1112,
        AirSyncBase_ContentId  = 0x1113,
        AirSyncBase_ContentLocation = 0x1114,
        AirSyncBase_IsInline   = 0x1115,
        AirSyncBase_NativeBodyType = 0x1116,
        AirSyncBase_ContentType = 0x1117,
        AirSyncBase_Location   = 0x1120   // 16.0+: container for DisplayName etc.
    };

    // ========================================================================
    // Email Tags (Code Page 0x02)
    // ========================================================================

    enum {
        Email_Attachment       = 0x0205,
        Email_Attachments      = 0x0206,
        Email_AttName          = 0x0207,
        Email_AttSize          = 0x0208,
        Email_Att0Id           = 0x0209,
        Email_AttMethod        = 0x020A,
        Email_AttRemoved       = 0x020B,
        Email_Body             = 0x020C,
        Email_BodySize         = 0x020D,
        Email_BodyTruncated    = 0x020E,
        Email_DateReceived     = 0x020F,
        Email_DisplayName      = 0x0210,
        Email_DisplayTo        = 0x0211,
        Email_Importance       = 0x0212,
        Email_MessageClass     = 0x0213,
        Email_Subject          = 0x0214,
        Email_Read             = 0x0215,
        Email_To               = 0x0216,
        Email_CC               = 0x0217,
        Email_From             = 0x0218,
        Email_ReplyTo          = 0x0219,
        Email_AllDayEvent      = 0x021A,
        Email_Categories       = 0x021B,
        Email_Category         = 0x021C,
        Email_DTStamp          = 0x021D,
        Email_EndTime          = 0x021E,
        Email_InstanceType     = 0x021F,
        Email_IntDBusyStatus   = 0x0220,
        Email_Location         = 0x0221,
        Email_MeetingRequest   = 0x0222,
        Email_Organizer        = 0x0223,
        Email_RecurrenceId     = 0x0224,
        Email_Reminder         = 0x0225,
        Email_ResponseRequested = 0x0226,
        Email_Recurrences      = 0x0227,
        Email_Recurrence       = 0x0228,
        Email_Sensitivity      = 0x0232,
        Email_TimeZone         = 0x0233,
        Email_GlobalObjId      = 0x0234,
        Email_ThreadTopic      = 0x0235,
        Email_MIMEData         = 0x0236,
        Email_MIMETruncated    = 0x0237,
        Email_MIMESize         = 0x0238,
        Email_InternetCPID     = 0x0239,
        Email_Flag             = 0x023A,
        Email_FlagStatus       = 0x023B,
        Email_ContentClass     = 0x023C,
        Email_FlagType         = 0x023D,
        Email_CompleteTime     = 0x023E
    };

    // ========================================================================
    // Move Tags (Code Page 0x05)
    // ========================================================================

    enum {
        Move_MoveItems         = 0x0505,
        Move_Move              = 0x0506,
        Move_SrcMsgId          = 0x0507,
        Move_SrcFldId          = 0x0508,
        Move_DstFldId          = 0x0509,
        Move_Response          = 0x050A,
        Move_Status            = 0x050B,
        Move_DstMsgId          = 0x050C
    };

    // ========================================================================
    // MeetingResponse Tags (Code Page 0x08)
    // Token values from [MS-ASWBXML] code page 8 (MeetingResponse). Used by
    // MeetingResponseCommand to accept/tentative/decline a meeting request.
    // ========================================================================

    enum {
        MeetingResponse_CalendarId      = 0x0805,
        MeetingResponse_CollectionId    = 0x0806,
        MeetingResponse_MeetingResponse = 0x0807,
        MeetingResponse_RequestId       = 0x0808,
        MeetingResponse_Request         = 0x0809,
        MeetingResponse_Result          = 0x080A,
        MeetingResponse_Status          = 0x080B,
        MeetingResponse_UserResponse    = 0x080C,
        MeetingResponse_InstanceId      = 0x080E
    };

    // ========================================================================
    // ComposeMail Tags (Code Page 0x15) - EAS 14.0+
    // Token values from [MS-ASWBXML] code page 21 (ComposeMail). In protocol
    // 14.0 and later the SendMail/SmartForward/SmartReply commands are WBXML
    // (this code page); in 12.x and earlier they POST the raw MIME as the body.
    // ========================================================================

    enum {
        ComposeMail_SendMail        = 0x1505,
        ComposeMail_SmartForward    = 0x1506,
        ComposeMail_SmartReply      = 0x1507,
        ComposeMail_SaveInSentItems = 0x1508,
        ComposeMail_ReplaceMime     = 0x1509,
        ComposeMail_Source          = 0x150B,
        ComposeMail_FolderId        = 0x150C,
        ComposeMail_ItemId          = 0x150D,
        ComposeMail_LongId          = 0x150E,
        ComposeMail_InstanceId      = 0x150F,
        ComposeMail_Mime            = 0x1510,
        ComposeMail_ClientId        = 0x1511,
        ComposeMail_Status          = 0x1512,
        ComposeMail_AccountId       = 0x1513
    };

    // Search Tags (Code Page 0x0F)
    // Token values from [MS-ASWBXML] code page 15 (Search); cross-checked against
    // the original webOS EasGalSearch binary (Search=0xF05, Store=0xF07, Name=0xF08,
    // Query=0xF09, Options=0xF0A, Range=0xF0B, Status=0xF0C, Result=0xF0E, Total=0xF10).
    // ========================================================================

    enum {
        Search_Search          = 0x0F05,
        Search_Stores          = 0x0F06,
        Search_Store           = 0x0F07,
        Search_Name            = 0x0F08,
        Search_Query           = 0x0F09,
        Search_Options         = 0x0F0A,
        Search_Range           = 0x0F0B,
        Search_Status          = 0x0F0C,
        Search_Response        = 0x0F0D,
        Search_Result          = 0x0F0E,
        Search_Properties      = 0x0F0F,
        Search_Total           = 0x0F10
    };

    // ========================================================================
    // GAL Tags (Code Page 0x10) - Global Address List
    // Token values from [MS-ASWBXML] code page 16 (GAL); cross-checked against the
    // original webOS EasGalSearchParser (DisplayName=0x1005, Phone=0x1006,
    // Office=0x1007, Title=0x1008, Company=0x1009, Alias=0x100A, FirstName=0x100B,
    // LastName=0x100C, HomePhone=0x100D, MobilePhone=0x100E, EmailAddress=0x100F).
    // ========================================================================

    enum {
        GAL_DisplayName        = 0x1005,
        GAL_Phone              = 0x1006,
        GAL_Office             = 0x1007,
        GAL_Title              = 0x1008,
        GAL_Company            = 0x1009,
        GAL_Alias              = 0x100A,
        GAL_FirstName          = 0x100B,
        GAL_LastName           = 0x100C,
        GAL_HomePhone          = 0x100D,
        GAL_MobilePhone        = 0x100E,
        GAL_EmailAddress       = 0x100F,
        GAL_Picture            = 0x1010,
        GAL_Status             = 0x1011,
        GAL_Data               = 0x1012
    };

    // Calendar Tags (Code Page 0x04) - [MS-ASCAL] / [MS-ASWBXML] code page 4
    // Token values cross-checked against the original webOS binary
    // (EasEventSyncParser::ParseEventFields / ParseAttendees). Note that
    // Reminder occupies 0x24, shifting StartTime to 0x27 and UID to 0x28.
    // ========================================================================

    enum {
        Calendar_TimeZone               = 0x0405,
        Calendar_AllDayEvent            = 0x0406,
        Calendar_Attendees              = 0x0407,
        Calendar_Attendee               = 0x0408,
        Calendar_AttendeeEmail          = 0x0409,
        Calendar_AttendeeName           = 0x040A,
        Calendar_Body                   = 0x040B,  // 2.5 legacy body
        Calendar_BusyStatus             = 0x040D,
        Calendar_Categories             = 0x040E,
        Calendar_Category               = 0x040F,
        Calendar_DtStamp                = 0x0411,
        Calendar_EndTime                = 0x0412,
        Calendar_Exception              = 0x0413,
        Calendar_Exceptions             = 0x0414,
        Calendar_ExceptionIsDeleted     = 0x0415,
        Calendar_ExceptionStartTime     = 0x0416,
        Calendar_Location               = 0x0417,
        Calendar_MeetingStatus          = 0x0418,
        Calendar_OrganizerEmail         = 0x0419,
        Calendar_OrganizerName          = 0x041A,
        Calendar_Recurrence             = 0x041B,
        Calendar_RecurrenceType         = 0x041C,
        Calendar_RecurrenceUntil        = 0x041D,
        Calendar_RecurrenceOccurrences  = 0x041E,
        Calendar_RecurrenceInterval     = 0x041F,
        Calendar_RecurrenceDayOfWeek    = 0x0420,
        Calendar_RecurrenceDayOfMonth   = 0x0421,
        Calendar_RecurrenceWeekOfMonth  = 0x0422,
        Calendar_RecurrenceMonthOfYear  = 0x0423,
        Calendar_Reminder               = 0x0424,
        Calendar_Sensitivity            = 0x0425,
        Calendar_Subject                = 0x0426,
        Calendar_StartTime              = 0x0427,
        Calendar_UID                    = 0x0428,
        Calendar_AttendeeStatus         = 0x0429,
        Calendar_AttendeeType           = 0x042A,
        Calendar_ClientUid              = 0x043C   // 16.0+
    };

    // ========================================================================
    // Contacts Tags (Code Page 0x01) - [MS-ASCNTC] / [MS-ASWBXML] code page 1
    // Token values cross-checked against EasContactSyncParser::ParseContactFields.
    // ========================================================================

    enum {
        Contacts_Anniversary            = 0x0105,
        Contacts_AssistantName          = 0x0106,
        Contacts_AssistantPhoneNumber   = 0x0107,
        Contacts_Birthday               = 0x0108,
        Contacts_Body                   = 0x0109,  // 2.5 legacy body
        Contacts_Business2PhoneNumber   = 0x010C,
        Contacts_BusinessCity           = 0x010D,
        Contacts_BusinessCountry        = 0x010E,
        Contacts_BusinessPostalCode     = 0x010F,
        Contacts_BusinessState          = 0x0110,
        Contacts_BusinessStreet         = 0x0111,
        Contacts_BusinessFaxNumber      = 0x0112,
        Contacts_BusinessPhoneNumber    = 0x0113,
        Contacts_CarPhoneNumber         = 0x0114,
        Contacts_Categories             = 0x0115,
        Contacts_Category               = 0x0116,
        Contacts_Children               = 0x0117,
        Contacts_Child                  = 0x0118,
        Contacts_CompanyName            = 0x0119,
        Contacts_Department             = 0x011A,
        Contacts_Email1Address          = 0x011B,
        Contacts_Email2Address          = 0x011C,
        Contacts_Email3Address          = 0x011D,
        Contacts_FileAs                 = 0x011E,
        Contacts_FirstName              = 0x011F,
        Contacts_Home2PhoneNumber       = 0x0120,
        Contacts_HomeCity               = 0x0121,
        Contacts_HomeCountry            = 0x0122,
        Contacts_HomePostalCode         = 0x0123,
        Contacts_HomeState              = 0x0124,
        Contacts_HomeStreet             = 0x0125,
        Contacts_HomeFaxNumber          = 0x0126,
        Contacts_HomePhoneNumber        = 0x0127,
        Contacts_JobTitle               = 0x0128,
        Contacts_LastName               = 0x0129,
        Contacts_MiddleName             = 0x012A,
        Contacts_MobilePhoneNumber      = 0x012B,
        Contacts_OfficeLocation         = 0x012C,
        Contacts_OtherCity              = 0x012D,
        Contacts_OtherCountry           = 0x012E,
        Contacts_OtherPostalCode        = 0x012F,
        Contacts_OtherState             = 0x0130,
        Contacts_OtherStreet            = 0x0131,
        Contacts_PagerNumber            = 0x0132,
        Contacts_RadioPhoneNumber       = 0x0133,
        Contacts_Spouse                 = 0x0134,
        Contacts_Suffix                 = 0x0135,
        Contacts_Title                  = 0x0136,
        Contacts_WebPage                = 0x0137,
        Contacts_YomiCompanyName        = 0x0138,
        Contacts_YomiFirstName          = 0x0139,
        Contacts_YomiLastName           = 0x013A,
        Contacts_Picture                = 0x013C
    };

    // ========================================================================
    // Contacts2 Tags (Code Page 0x0C) - [MS-ASCNTC] / [MS-ASWBXML] code page 12
    // ========================================================================

    enum {
        Contacts2_CustomerId            = 0x0C05,
        Contacts2_GovernmentId          = 0x0C06,
        Contacts2_IMAddress             = 0x0C07,
        Contacts2_IMAddress2            = 0x0C08,
        Contacts2_IMAddress3            = 0x0C09,
        Contacts2_ManagerName           = 0x0C0A,
        Contacts2_CompanyMainPhone      = 0x0C0B,
        Contacts2_AccountName           = 0x0C0C,
        Contacts2_NickName              = 0x0C0D,
        Contacts2_MMS                   = 0x0C0E
    };

    // ========================================================================
    // Tasks Tags (Code Page 0x09) - [MS-ASTASK] / [MS-ASWBXML] code page 9
    // Token values cross-checked against EasTaskSyncParser::ParseTaskFields.
    // ========================================================================

    enum {
        Tasks_Body                      = 0x0905,  // 2.5 legacy body
        Tasks_Categories                = 0x0908,
        Tasks_Category                  = 0x0909,
        Tasks_Complete                  = 0x090A,
        Tasks_DateCompleted             = 0x090B,
        Tasks_DueDate                   = 0x090C,
        Tasks_UtcDueDate                = 0x090D,
        Tasks_Importance                = 0x090E,
        Tasks_ReminderSet               = 0x091B,
        Tasks_ReminderTime              = 0x091C,
        Tasks_Sensitivity               = 0x091D,
        Tasks_StartDate                 = 0x091E,
        Tasks_UtcStartDate              = 0x091F,
        Tasks_Subject                   = 0x0920
    };

    // ========================================================================
    // Find Tags (Code Page 0x19) - EAS 16.0+
    // ========================================================================

    enum {
        Find_Find              = 0x1905,
        Find_SearchId          = 0x1906,
        Find_ExecuteSearch     = 0x1907,
        Find_MailBoxSearchCriterion = 0x1908,
        Find_Query             = 0x1909,
        Find_Status            = 0x190A,
        Find_FreeText          = 0x190B,
        Find_Options           = 0x190C,
        Find_Range             = 0x190D,
        Find_DeepTraversal     = 0x190E,
        Find_Response          = 0x190F,
        Find_Result            = 0x1910,
        Find_Properties        = 0x1911,
        Find_Preview           = 0x1912,
        Find_HasAttachments    = 0x1913,
        Find_Total             = 0x1914,
        Find_DisplayCc         = 0x1915,
        Find_DisplayBcc        = 0x1916,
        Find_GalSearchCriterion = 0x1917
    };

    // ========================================================================
    // ItemOperations Tags (Code Page 0x14) - EAS 12.0+
    //
    // Token values from [MS-ASWBXML] code page 20 (ItemOperations). Cross-checked
    // against the Z-Push wbxmldefs table and the ItemOperations request/response
    // schema in [MS-ASCMD] 2.2.3.* (Fetch/Store/Properties/Data/Response/Status).
    // ========================================================================

    enum {
        ItemOperations_ItemOperations      = 0x1405,
        ItemOperations_Fetch               = 0x1406,
        ItemOperations_Store               = 0x1407,
        ItemOperations_Options             = 0x1408,
        ItemOperations_Range               = 0x1409,
        ItemOperations_Total               = 0x140A,
        ItemOperations_Properties          = 0x140B,
        ItemOperations_Data                = 0x140C,
        ItemOperations_Status              = 0x140D,
        ItemOperations_Response            = 0x140E,
        ItemOperations_Version             = 0x140F,
        ItemOperations_Schema              = 0x1410,
        ItemOperations_Part                = 0x1411,
        ItemOperations_EmptyFolderContents = 0x1412,
        ItemOperations_DeleteSubFolders    = 0x1413,
        ItemOperations_UserName            = 0x1414,   // 12.1+
        ItemOperations_Password            = 0x1415,   // 12.1+
        ItemOperations_Move                = 0x1416,   // 14.0+
        ItemOperations_DstFldId            = 0x1417,   // 14.0+
        ItemOperations_ConversationId      = 0x1418,   // 14.0+
        ItemOperations_MoveAlways          = 0x1419    // 14.0+
    };

} // namespace EasTagCode

#endif /* EASTAGCODE_H_ */
