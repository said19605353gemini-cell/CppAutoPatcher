#pragma once

#include <array>
#include <string>

namespace patcher {

enum class AppLanguage {
    Tr,
    En,
    De,
    Es,
    Pl,
    Ro,
    Pt,
    Ru
};

inline constexpr std::array<AppLanguage, 8> kAllLanguages = {
    AppLanguage::Tr,
    AppLanguage::En,
    AppLanguage::De,
    AppLanguage::Es,
    AppLanguage::Pl,
    AppLanguage::Ro,
    AppLanguage::Pt,
    AppLanguage::Ru
};

std::wstring LanguageCode(AppLanguage lang);
std::wstring LanguageBadge(AppLanguage lang);
std::wstring LanguageDisplayName(AppLanguage lang);
AppLanguage ParseLanguageCode(const std::string& code);
AppLanguage NextLanguage(AppLanguage lang);

struct UiStrings {
    // Ana Pencere & Durumlar
    const wchar_t* defaultWindowTitle;
    const wchar_t* ready;
    const wchar_t* starting;
    const wchar_t* cancelling;
    const wchar_t* cancelled;
    const wchar_t* working;
    const wchar_t* errorBadge;
    const wchar_t* readyBadge;
    const wchar_t* noServerBadge;
    const wchar_t* serverSingular;
    const wchar_t* serversPlural;
    const wchar_t* backupSuffix;
    const wchar_t* serversPill;
    const wchar_t* serverUrlPill;
    const wchar_t* srvBarLabel;
    const wchar_t* srvBtnAddQuick;
    const wchar_t* srvBtnManage;
    const wchar_t* lblChecked;
    const wchar_t* lblUpToDate;
    const wchar_t* lblDownloaded;
    const wchar_t* lblErrors;
    const wchar_t* activityLogTitle;
    const wchar_t* tabNewsTitle;
    const wchar_t* newsLoadingTitle;
    const wchar_t* newsLoadingSub;
    const wchar_t* newsErrorTitle;
    const wchar_t* newsErrorSub;
    const wchar_t* filePrefix;
    const wchar_t* waiting;
    const wchar_t* fetchingManifest;
    const wchar_t* allFilesVerified;
    const wchar_t* totalProgress;
    const wchar_t* downloadedFilesFmt;
    const wchar_t* verifiedFilesFmt;
    const wchar_t* btnRescan;
    const wchar_t* btnCancel;
    const wchar_t* btnGameConfig;
    const wchar_t* btnSettings;
    const wchar_t* btnOpenFolder;
    const wchar_t* btnLaunchGame;
    const wchar_t* btnUpdating;

    // Mesaj Kutulari
    const wchar_t* msgTitleInfo;
    const wchar_t* msgTitleWarn;
    const wchar_t* msgTitleErr;
    const wchar_t* msgTitleNotFound;
    const wchar_t* msgSettingsLocked;
    const wchar_t* msgNoLaunchExe;
    const wchar_t* msgNoConfigExe;
    const wchar_t* msgFileNotFoundFmt1;
    const wchar_t* msgFileNotFoundFmt2;
    const wchar_t* msgLaunchFailed;

    // Patch Engine Mesajlari
    const wchar_t* peConnecting;
    const wchar_t* peConfigMissing;
    const wchar_t* peConfigMissingSummary;
    const wchar_t* peTargetDir;
    const wchar_t* peServerCount;
    const wchar_t* peServerWord;
    const wchar_t* peFetchingManifestFrom;
    const wchar_t* peManifestUrlLog;
    const wchar_t* peCancelledLog;
    const wchar_t* peCancelledSummary;
    const wchar_t* peUnreachable;
    const wchar_t* peManifestFail;
    const wchar_t* peManifestParseFail;
    const wchar_t* peManifestSuccess;
    const wchar_t* peAllServersFailed;
    const wchar_t* peManifestFailedHeadline;
    const wchar_t* peTotalEntriesVerify;
    const wchar_t* peVerifyingLocal;
    const wchar_t* peVerifyCancelled;
    const wchar_t* peReasonMissing;
    const wchar_t* peReasonSizeMismatch;
    const wchar_t* peReasonReadErr;
    const wchar_t* peReasonHashMismatch;
    const wchar_t* peWillDownload;
    const wchar_t* peUpToDateEntry;
    const wchar_t* peAllUpToDateLog1;
    const wchar_t* peAllUpToDateLog2;
    const wchar_t* peAllUpToDateHeadline;
    const wchar_t* peReadyToPlay;
    const wchar_t* peDownloadingHeadline;
    const wchar_t* peDownloadingItem;
    const wchar_t* peDownloadCancelled;
    const wchar_t* peServerUnreachable;
    const wchar_t* peNoCandidates;
    const wchar_t* peResumingFrom;
    const wchar_t* peHashMismatchErr;
    const wchar_t* peVerifiedSaved;
    const wchar_t* peServerFailover;
    const wchar_t* peAllServersDownloadFail;
    const wchar_t* peCompletedWithErrors;
    const wchar_t* peFailedHeadline;
    const wchar_t* peSummaryUpdated1;
    const wchar_t* peSummaryUpdated2;
    const wchar_t* peSummaryUpdated3;
    const wchar_t* peCompletedLog;
    const wchar_t* peCompletedHeadline;

    // Ayarlar Penceresi
    const wchar_t* dlgTitle;
    const wchar_t* dlgServersHeader;
    const wchar_t* dlgColName;
    const wchar_t* dlgColManifest;
    const wchar_t* dlgColBase;
    const wchar_t* dlgBtnAddSrv;
    const wchar_t* dlgBtnEditSrv;
    const wchar_t* dlgBtnDelSrv;
    const wchar_t* dlgBtnMoveUp;
    const wchar_t* dlgBtnMoveDown;
    const wchar_t* dlgNote;
    const wchar_t* dlgLblLaunchExe;
    const wchar_t* dlgLblConfigExe;
    const wchar_t* dlgLblWinTitle;
    const wchar_t* dlgLblManifestFile;
    const wchar_t* dlgLblIndexUrl;
    const wchar_t* dlgLblLanguage;
    const wchar_t* dlgLblToken;
    const wchar_t* dlgChkAutoStart;
    const wchar_t* dlgChkApi;
    const wchar_t* dlgBtnSaveStart;
    const wchar_t* dlgBtnCancel;
    const wchar_t* dlgMsgSelectToEdit;
    const wchar_t* dlgMsgNeedOneServer;
    const wchar_t* dlgMsgServerRequired;

    // Sunucu Ekle / Duzenle Alt Penceresi
    const wchar_t* srvAddTitle;
    const wchar_t* srvEditTitle;
    const wchar_t* srvLblName;
    const wchar_t* srvLblManifest;
    const wchar_t* srvLblBase;
    const wchar_t* srvLblIndexFile;
    const wchar_t* srvBtnDerive;
    const wchar_t* srvTip;
    const wchar_t* srvBtnOk;
    const wchar_t* srvMsgInvalidManifest;
    const wchar_t* srvMsgInvalidUrl;
};

const UiStrings& GetStrings(AppLanguage lang);

} // namespace patcher
