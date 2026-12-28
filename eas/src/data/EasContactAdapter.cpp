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

#include "data/EasContactAdapter.h"
#include "wbxml/WbxmlEncoder.h"
#include "wbxml/EasTagCode.h"

const char* const EasContactAdapter::EAS_CONTACT_KIND = "com.palm.contact.eas:1";
const char* const EasContactAdapter::SERVER_ID = "serverId";

EasContactAdapter::EasContactAdapter()
{
}

EasContactAdapter::~EasContactAdapter()
{
}

void EasContactAdapter::ParseFromEas(const MojObject& easData, MojObject& dbObj)
{
    bool found;

    // Set kind
    dbObj.putString("_kind", EAS_CONTACT_KIND);

    // Server ID
    MojString serverId;
    if (easData.get("serverId", serverId, found) == MojErrNone && found) {
        dbObj.putString(SERVER_ID, serverId.data());
    }

    // Parse name
    ParseName(easData, dbObj);

    // Parse phone numbers
    MojObject phones;
    ParsePhoneNumbers(easData, phones);
    if (phones.size() > 0) {
        dbObj.put("phoneNumbers", phones);
    }

    // Parse emails
    MojObject emails;
    ParseEmails(easData, emails);
    if (emails.size() > 0) {
        dbObj.put("emails", emails);
    }

    // Parse addresses
    MojObject addresses;
    ParseAddresses(easData, addresses);
    if (addresses.size() > 0) {
        dbObj.put("addresses", addresses);
    }

    // Parse organization
    MojObject org;
    ParseOrganization(easData, org);
    if (!org.empty()) {
        MojObject orgs;
        orgs.push(org);
        dbObj.put("organizations", orgs);
    }

    // Notes/comments
    MojString body;
    if (easData.get("body", body, found) == MojErrNone && found) {
        // "note", one string: what the Contacts app shows and edits.
        dbObj.putString("note", body.data());
    }

    // Birthday
    MojString birthday;
    if (easData.get("birthday", birthday, found) == MojErrNone && found) {
        dbObj.putString("birthday", birthday.data());
    }

    // Photo (base64 encoded)
    MojString photo;
    if (easData.get("picture", photo, found) == MojErrNone && found) {
        MojObject photoObj;
        photoObj.putString("value", photo.data());
        photoObj.putString("type", "base64");
        MojObject photos;
        photos.push(photoObj);
        dbObj.put("photos", photos);
    }
}

void EasContactAdapter::SerializeToEas(const MojObject& dbObj, MojObject& easData)
{
    bool found;

    // Server ID
    MojString serverId;
    if (dbObj.get(SERVER_ID, serverId, found) == MojErrNone && found) {
        easData.putString("serverId", serverId.data());
    }

    // Serialize name
    SerializeName(dbObj, easData);

    // Serialize phone numbers - MojObject get returns bool directly
    MojObject phones;
    if (dbObj.get("phoneNumbers", phones)) {
        SerializePhoneNumbers(phones, easData);
    }

    // Serialize emails - MojObject get returns bool directly
    MojObject emails;
    if (dbObj.get("emails", emails)) {
        SerializeEmails(emails, easData);
    }

    // Serialize addresses - MojObject get returns bool directly
    MojObject addresses;
    if (dbObj.get("addresses", addresses)) {
        SerializeAddresses(addresses, easData);
    }

    // Organization (first entry): the reverse of ParseOrganization.
    MojObject orgs;
    if (dbObj.get("organizations", orgs) && orgs.size() > 0) {
        MojObject::ConstArrayIterator it = orgs.arrayBegin();
        if (it != orgs.arrayEnd()) {
            MojString v;
            if (it->get("name", v, found) == MojErrNone && found) {
                easData.putString("companyName", v.data());
            }
            if (it->get("department", v, found) == MojErrNone && found) {
                easData.putString("department", v.data());
            }
            if (it->get("title", v, found) == MojErrNone && found) {
                easData.putString("jobTitle", v.data());
            }
            if (it->get("location", v, found) == MojErrNone && found) {
                easData.putString("officeLocation", v.data());
            }
        }
    }

    MojString birthday;
    if (dbObj.get("birthday", birthday, found) == MojErrNone && found) {
        easData.putString("birthday", birthday.data());
    }

    // Notes: "note" is the Contacts app's; "notes" [{value}] is what earlier
    // builds of this service stored.
    MojString noteVal;
    if (dbObj.get("note", noteVal, found) == MojErrNone && found) {
        easData.putString("body", noteVal.data());
    } else {
        MojObject notes;
        if (dbObj.get("notes", notes) && notes.type() == MojObject::TypeArray && notes.size() > 0) {
            MojObject::ConstArrayIterator it = notes.arrayBegin();
            if (it != notes.arrayEnd() && it->get("value", noteVal, found) == MojErrNone && found) {
                easData.putString("body", noteVal.data());
            }
        }
    }
}

void EasContactAdapter::ParseName(const MojObject& easData, MojObject& dbObj)
{
    bool found;
    MojObject name;

    MojString firstName;
    if (easData.get("firstName", firstName, found) == MojErrNone && found) {
        name.putString("givenName", firstName.data());
    }

    MojString lastName;
    if (easData.get("lastName", lastName, found) == MojErrNone && found) {
        name.putString("familyName", lastName.data());
    }

    MojString middleName;
    if (easData.get("middleName", middleName, found) == MojErrNone && found) {
        name.putString("middleName", middleName.data());
    }

    MojString title;
    if (easData.get("title", title, found) == MojErrNone && found) {
        name.putString("honorificPrefix", title.data());
    }

    MojString suffix;
    if (easData.get("suffix", suffix, found) == MojErrNone && found) {
        name.putString("honorificSuffix", suffix.data());
    }

    MojString nickname;
    if (easData.get("nickName", nickname, found) == MojErrNone && found) {
        dbObj.putString("nickname", nickname.data());
    }

    if (!name.empty()) {
        dbObj.put("name", name);
    }
}

void EasContactAdapter::ParsePhoneNumbers(const MojObject& easData, MojObject& phones)
{
    bool found;
    
    // EAS phone field mappings
    struct PhoneMapping {
        const char* easField;
        const char* type;
    };
    
    // webOS stores the phone type as a "type_*" token (the Contacts app maps it to a
    // label); a bare "mobile" matches nothing and renders as the wrong label (e.g.
    // "Teams"). Map every EAS phone field to a token in the standard webOS set.
    static const PhoneMapping mappings[] = {
        {"homePhoneNumber", "type_home"},
        {"home2PhoneNumber", "type_home"},
        {"businessPhoneNumber", "type_work"},
        {"business2PhoneNumber", "type_work"},
        {"mobilePhoneNumber", "type_mobile"},
        {"carPhoneNumber", "type_other"},
        {"homeFaxNumber", "type_home_fax"},
        {"businessFaxNumber", "type_work_fax"},
        {"pagerNumber", "type_pager"},
        {"assistantPhoneNumber", "type_other"},
        {"companyMainPhone", "type_work"},
        {"radioPhoneNumber", "type_other"}
    };

    for (size_t i = 0; i < sizeof(mappings)/sizeof(mappings[0]); ++i) {
        MojString value;
        if (easData.get(mappings[i].easField, value, found) == MojErrNone && found && value.length() > 0) {
            MojObject phone;
            phone.putString("value", value.data());
            phone.putString("type", mappings[i].type);
            phones.push(phone);
        }
    }
}

void EasContactAdapter::ParseEmails(const MojObject& easData, MojObject& emails)
{
    bool found;

    // EAS supports up to 3 email addresses. Exchange often sends each as a full
    // RFC 822 mailbox, '"Display Name" <addr@domain>'; store just the bare address
    // (webOS expects it) and tag the type with the "type_*" token the app maps.
    MojString email1, email2, email3;

    if (easData.get("email1Address", email1, found) == MojErrNone && found && email1.length() > 0) {
        MojObject email;
        email.putString("value", ExtractEmailAddress(email1.data()).c_str());
        email.putString("type", "type_work");
        email.putBool("primary", true);
        emails.push(email);
    }

    if (easData.get("email2Address", email2, found) == MojErrNone && found && email2.length() > 0) {
        MojObject email;
        email.putString("value", ExtractEmailAddress(email2.data()).c_str());
        email.putString("type", "type_home");
        emails.push(email);
    }

    if (easData.get("email3Address", email3, found) == MojErrNone && found && email3.length() > 0) {
        MojObject email;
        email.putString("value", ExtractEmailAddress(email3.data()).c_str());
        email.putString("type", "type_other");
        emails.push(email);
    }
}

// Reduce an EAS email value to a bare address. Exchange sends email fields as a
// full RFC 822 mailbox like '"Last, First" <addr@domain>'; prefer the part inside
// the angle brackets, else strip surrounding quotes/whitespace.
std::string EasContactAdapter::ExtractEmailAddress(const std::string& raw)
{
    std::string::size_type lt = raw.find('<');
    std::string::size_type gt = raw.find('>', lt == std::string::npos ? 0 : lt);
    std::string addr;
    if (lt != std::string::npos && gt != std::string::npos && gt > lt) {
        addr = raw.substr(lt + 1, gt - lt - 1);
    } else {
        addr = raw;
    }
    // Trim whitespace and stray quotes.
    std::string::size_type b = addr.find_first_not_of(" \t\"'");
    std::string::size_type e = addr.find_last_not_of(" \t\"'");
    if (b == std::string::npos) {
        return raw;  // nothing usable; keep original rather than emptying it
    }
    return addr.substr(b, e - b + 1);
}

void EasContactAdapter::ParseAddresses(const MojObject& easData, MojObject& addresses)
{
    bool found;

    // Parse home address
    MojString homeStreet, homeCity, homeState, homePostal, homeCountry;
    bool hasHome = false;
    MojObject homeAddr;

    if (easData.get("homeAddressStreet", homeStreet, found) == MojErrNone && found && homeStreet.length() > 0) {
        homeAddr.putString("streetAddress", homeStreet.data());
        hasHome = true;
    }
    if (easData.get("homeAddressCity", homeCity, found) == MojErrNone && found && homeCity.length() > 0) {
        homeAddr.putString("locality", homeCity.data());
        hasHome = true;
    }
    if (easData.get("homeAddressState", homeState, found) == MojErrNone && found && homeState.length() > 0) {
        homeAddr.putString("region", homeState.data());
        hasHome = true;
    }
    if (easData.get("homeAddressPostalCode", homePostal, found) == MojErrNone && found && homePostal.length() > 0) {
        homeAddr.putString("postalCode", homePostal.data());
        hasHome = true;
    }
    if (easData.get("homeAddressCountry", homeCountry, found) == MojErrNone && found && homeCountry.length() > 0) {
        homeAddr.putString("country", homeCountry.data());
        hasHome = true;
    }

    if (hasHome) {
        // "type_*" like the phone numbers: the token the Contacts app maps.
        homeAddr.putString("type", "type_home");
        addresses.push(homeAddr);
    }

    // Parse business address
    MojString bizStreet, bizCity, bizState, bizPostal, bizCountry;
    bool hasBiz = false;
    MojObject bizAddr;

    if (easData.get("businessAddressStreet", bizStreet, found) == MojErrNone && found && bizStreet.length() > 0) {
        bizAddr.putString("streetAddress", bizStreet.data());
        hasBiz = true;
    }
    if (easData.get("businessAddressCity", bizCity, found) == MojErrNone && found && bizCity.length() > 0) {
        bizAddr.putString("locality", bizCity.data());
        hasBiz = true;
    }
    if (easData.get("businessAddressState", bizState, found) == MojErrNone && found && bizState.length() > 0) {
        bizAddr.putString("region", bizState.data());
        hasBiz = true;
    }
    if (easData.get("businessAddressPostalCode", bizPostal, found) == MojErrNone && found && bizPostal.length() > 0) {
        bizAddr.putString("postalCode", bizPostal.data());
        hasBiz = true;
    }
    if (easData.get("businessAddressCountry", bizCountry, found) == MojErrNone && found && bizCountry.length() > 0) {
        bizAddr.putString("country", bizCountry.data());
        hasBiz = true;
    }

    if (hasBiz) {
        bizAddr.putString("type", "type_work");
        addresses.push(bizAddr);
    }
}

void EasContactAdapter::ParseOrganization(const MojObject& easData, MojObject& org)
{
    bool found;

    MojString company;
    if (easData.get("companyName", company, found) == MojErrNone && found && company.length() > 0) {
        org.putString("name", company.data());
    }

    MojString department;
    if (easData.get("department", department, found) == MojErrNone && found && department.length() > 0) {
        org.putString("department", department.data());
    }

    MojString jobTitle;
    if (easData.get("jobTitle", jobTitle, found) == MojErrNone && found && jobTitle.length() > 0) {
        org.putString("title", jobTitle.data());
    }

    MojString officeLocation;
    if (easData.get("officeLocation", officeLocation, found) == MojErrNone && found && officeLocation.length() > 0) {
        org.putString("location", officeLocation.data());
    }
}

void EasContactAdapter::SerializeName(const MojObject& dbObj, MojObject& easData)
{
    bool found;
    MojObject name;

    // MojObject get returns bool directly
    if (dbObj.get("name", name)) {
        MojString givenName, familyName, middleName, prefix, suffix;

        if (name.get("givenName", givenName, found) == MojErrNone && found) {
            easData.putString("firstName", givenName.data());
        }
        if (name.get("familyName", familyName, found) == MojErrNone && found) {
            easData.putString("lastName", familyName.data());
        }
        if (name.get("middleName", middleName, found) == MojErrNone && found) {
            easData.putString("middleName", middleName.data());
        }
        if (name.get("honorificPrefix", prefix, found) == MojErrNone && found) {
            easData.putString("title", prefix.data());
        }
        if (name.get("honorificSuffix", suffix, found) == MojErrNone && found) {
            easData.putString("suffix", suffix.data());
        }
    }

    MojString nickname;
    if (dbObj.get("nickname", nickname, found) == MojErrNone && found) {
        easData.putString("nickName", nickname.data());
    }
}

void EasContactAdapter::SerializePhoneNumbers(const MojObject& phones, MojObject& easData)
{
    // Map back to EAS fields based on type
    MojObject::ConstArrayIterator it = phones.arrayBegin();
    int homeCount = 0, workCount = 0, mobileCount = 0;

    // EAS has one element per kind of number. A number whose own element is
    // taken (the app lets a contact have two mobiles), or of a type EAS has no
    // element for, goes in one of these instead of being dropped; it comes
    // back as type "other".
    static const char* const kSpare[] = { "carPhoneNumber", "radioPhoneNumber" };
    size_t spare = 0;
    const size_t spareCount = sizeof(kSpare) / sizeof(kSpare[0]);

    for (; it != phones.arrayEnd(); ++it) {
        bool found;
        MojString value, type;

        if (it->get("value", value, found) != MojErrNone || !found) continue;
        it->get("type", type, found);

        // The stored type is the webOS "type_*" token (see ParsePhoneNumbers);
        // accept the bare form as well.
        const char* typeStr = type.data();
        if (strncmp(typeStr, "type_", 5) == 0) {
            typeStr += 5;
        }

        if (value.empty()) {
            continue;
        }

        const char* key = NULL;
        if (strcmp(typeStr, "mobile") == 0) {
            key = (mobileCount++ == 0) ? "mobilePhoneNumber" : NULL;
        } else if (strcmp(typeStr, "home") == 0) {
            key = (homeCount == 0) ? "homePhoneNumber" : (homeCount == 1) ? "home2PhoneNumber" : NULL;
            homeCount++;
        } else if (strcmp(typeStr, "work") == 0) {
            key = (workCount == 0) ? "businessPhoneNumber"
                                   : (workCount == 1) ? "business2PhoneNumber" : NULL;
            workCount++;
        } else if (strcmp(typeStr, "homeFax") == 0 || strcmp(typeStr, "home_fax") == 0) {
            key = "homeFaxNumber";
        } else if (strcmp(typeStr, "workFax") == 0 || strcmp(typeStr, "work_fax") == 0) {
            key = "businessFaxNumber";
        } else if (strcmp(typeStr, "pager") == 0) {
            key = "pagerNumber";
        }
        if (key != NULL && easData.contains(key)) {
            key = NULL;         // a second fax or pager
        }
        if (key == NULL && spare < spareCount) {
            key = kSpare[spare++];
        }
        if (key != NULL) {
            easData.putString(key, value.data());
        }
    }
}

void EasContactAdapter::SerializeEmails(const MojObject& emails, MojObject& easData)
{
    MojObject::ConstArrayIterator it = emails.arrayBegin();
    int count = 0;

    for (; it != emails.arrayEnd() && count < 3; ++it, ++count) {
        bool found;
        MojString value;

        if (it->get("value", value, found) != MojErrNone || !found) continue;

        switch (count) {
            case 0: easData.putString("email1Address", value.data()); break;
            case 1: easData.putString("email2Address", value.data()); break;
            case 2: easData.putString("email3Address", value.data()); break;
        }
    }
}

void EasContactAdapter::SerializeAddresses(const MojObject& addresses, MojObject& easData)
{
    MojObject::ConstArrayIterator it = addresses.arrayBegin();

    for (; it != addresses.arrayEnd(); ++it) {
        bool found;
        MojString type;
        it->get("type", type, found);

        const char* typeStr = type.data();
        if (strncmp(typeStr, "type_", 5) == 0) {
            typeStr += 5;
        }

        const char* prefix = "";
        if (strcmp(typeStr, "home") == 0) {
            prefix = "homeAddress";
        } else if (strcmp(typeStr, "work") == 0) {
            prefix = "businessAddress";
        } else {
            continue;  // Skip other types
        }

        MojString street, city, state, postal, country;
        char fieldName[64];

        if (it->get("streetAddress", street, found) == MojErrNone && found) {
            snprintf(fieldName, sizeof(fieldName), "%sStreet", prefix);
            easData.putString(fieldName, street.data());
        }
        if (it->get("locality", city, found) == MojErrNone && found) {
            snprintf(fieldName, sizeof(fieldName), "%sCity", prefix);
            easData.putString(fieldName, city.data());
        }
        if (it->get("region", state, found) == MojErrNone && found) {
            snprintf(fieldName, sizeof(fieldName), "%sState", prefix);
            easData.putString(fieldName, state.data());
        }
        if (it->get("postalCode", postal, found) == MojErrNone && found) {
            snprintf(fieldName, sizeof(fieldName), "%sPostalCode", prefix);
            easData.putString(fieldName, postal.data());
        }
        if (it->get("country", country, found) == MojErrNone && found) {
            snprintf(fieldName, sizeof(fieldName), "%sCountry", prefix);
            easData.putString(fieldName, country.data());
        }
    }
}

namespace {

// SerializeToEas key -> Contacts code page element.
const struct {
    const char*         key;
    EasTagCode::EasTag  tag;
} kFields[] = {
    { "firstName",                  EasTagCode::Contacts_FirstName },
    { "lastName",                   EasTagCode::Contacts_LastName },
    { "middleName",                 EasTagCode::Contacts_MiddleName },
    { "title",                      EasTagCode::Contacts_Title },
    { "suffix",                     EasTagCode::Contacts_Suffix },
    { "companyName",                EasTagCode::Contacts_CompanyName },
    { "department",                 EasTagCode::Contacts_Department },
    { "jobTitle",                   EasTagCode::Contacts_JobTitle },
    { "officeLocation",             EasTagCode::Contacts_OfficeLocation },
    { "mobilePhoneNumber",          EasTagCode::Contacts_MobilePhoneNumber },
    { "homePhoneNumber",            EasTagCode::Contacts_HomePhoneNumber },
    { "home2PhoneNumber",           EasTagCode::Contacts_Home2PhoneNumber },
    { "businessPhoneNumber",        EasTagCode::Contacts_BusinessPhoneNumber },
    { "business2PhoneNumber",       EasTagCode::Contacts_Business2PhoneNumber },
    { "homeFaxNumber",              EasTagCode::Contacts_HomeFaxNumber },
    { "businessFaxNumber",          EasTagCode::Contacts_BusinessFaxNumber },
    { "pagerNumber",                EasTagCode::Contacts_PagerNumber },
    { "carPhoneNumber",             EasTagCode::Contacts_CarPhoneNumber },
    { "radioPhoneNumber",           EasTagCode::Contacts_RadioPhoneNumber },
    { "email1Address",              EasTagCode::Contacts_Email1Address },
    { "email2Address",              EasTagCode::Contacts_Email2Address },
    { "email3Address",              EasTagCode::Contacts_Email3Address },
    { "homeAddressStreet",          EasTagCode::Contacts_HomeStreet },
    { "homeAddressCity",            EasTagCode::Contacts_HomeCity },
    { "homeAddressState",           EasTagCode::Contacts_HomeState },
    { "homeAddressPostalCode",      EasTagCode::Contacts_HomePostalCode },
    { "homeAddressCountry",         EasTagCode::Contacts_HomeCountry },
    { "businessAddressStreet",      EasTagCode::Contacts_BusinessStreet },
    { "businessAddressCity",        EasTagCode::Contacts_BusinessCity },
    { "businessAddressState",       EasTagCode::Contacts_BusinessState },
    { "businessAddressPostalCode",  EasTagCode::Contacts_BusinessPostalCode },
    { "businessAddressCountry",     EasTagCode::Contacts_BusinessCountry }
};

}  // namespace

namespace {

// A note stored by an earlier build that asked the server for HTML bodies. It
// is markup, not what the user typed, and must not be uploaded as plain text.
bool IsMarkup(const MojString& text)
{
    const char* p = text.data();
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        ++p;
    }
    return *p == '<';
}

}  // namespace

void EasContactAdapter::EncodeToWbxml(const MojObject& dbObj, WbxmlEncoder& encoder)
{
    MojObject easData;
    SerializeToEas(dbObj, easData);

    bool found = false;
    MojString value;

    // Note text travels as an AirSyncBase Body (plain text) in protocol 12.0+.
    if (easData.get("body", value, found) == MojErrNone && found && !value.empty() &&
        !IsMarkup(value)) {
        encoder.StartTag(EasTagCode::AirSyncBase_Body);
        encoder.TextInt(EasTagCode::AirSyncBase_Type, 1);
        encoder.Text(EasTagCode::AirSyncBase_Data, value.data());
        encoder.EndTag(EasTagCode::AirSyncBase_Body);
    }

    for (size_t i = 0; i < sizeof(kFields) / sizeof(kFields[0]); ++i) {
        if (easData.get(kFields[i].key, value, found) == MojErrNone && found && !value.empty()) {
            encoder.Text(kFields[i].tag, value.data());
        }
    }
}

void EasContactAdapter::EncodeSupported(WbxmlEncoder& encoder)
{
    // The elements this client manages. Listing them in <Supported> when the
    // collection is primed makes every other contact property "ghosted": the
    // server keeps it when a <Change> from us leaves it out, instead of deleting
    // what we never modelled (picture, IM addresses, spouse, ...).
    encoder.StartTag(EasTagCode::AirSync_Supported);
    for (size_t i = 0; i < sizeof(kFields) / sizeof(kFields[0]); ++i) {
        encoder.EmptyTag(kFields[i].tag);
    }
    encoder.EndTag(EasTagCode::AirSync_Supported);
}
