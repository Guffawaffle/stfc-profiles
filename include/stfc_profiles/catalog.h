#pragma once

#include <filesystem>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace stfc::profiles {

// Numeric process-observation evidence only. No executable, arguments, account
// data or browser URL is included in a diagnostic.
struct ProcessInspectionDiagnostic {
  struct Call { int result = 0; int error = 0; };
  std::string stage;
  std::uint32_t process_id = 0;
  int expected_info_bytes = 0;
  Call proc_pidinfo;
  std::optional<Call> kill;
  std::optional<Call> proc_pidpath;

  // Early runtime failures may precede a coordinator response. Preserve the
  // same numeric evidence in the host's existing startup log without JSON I/O.
  std::string Description() const {
    std::string text = "Process inspection v1 (macos): stage=" + stage
        + " processId=" + std::to_string(process_id)
        + " proc_pidinfo.result=" + std::to_string(proc_pidinfo.result)
        + " errno=" + std::to_string(proc_pidinfo.error)
        + " expectedBytes=" + std::to_string(expected_info_bytes);
    if (kill) text += " kill.result=" + std::to_string(kill->result) + " errno=" + std::to_string(kill->error);
    if (proc_pidpath) text += " proc_pidpath.result=" + std::to_string(proc_pidpath->result)
        + " errno=" + std::to_string(proc_pidpath->error);
    return text;
  }
};

class CatalogError : public std::runtime_error {
public:
  CatalogError(std::string code, std::string message,
               std::optional<ProcessInspectionDiagnostic> diagnostic = std::nullopt)
      : std::runtime_error(std::move(message)), code_(std::move(code)), diagnostic_(std::move(diagnostic)) {}
  const std::string& Code() const noexcept { return code_; }
  const std::optional<ProcessInspectionDiagnostic>& ProcessDiagnostic() const noexcept { return diagnostic_; }
private:
  std::string code_;
  std::optional<ProcessInspectionDiagnostic> diagnostic_;
};

std::filesystem::path DefaultCatalogRoot();

// UTF-8 JSON apiVersion 1 (isolated profiles) or 2 (typed profiles). The catalog owns all metadata and
// lifecycle mutations. Account secrets are never part of this interface.
// Request fields: apiVersion, operation, root?, id?, name?, gameDirectory?,
// expectedRevision?, archived?. Runtime launch returns ready only after the
// requested process identity has reported installed isolation. Version 2 adds
// ensure-default, resolve-default and launch-ordinary for the metadata-only
// windows-user descriptor; ordinary startup never claims isolation readiness.
// Version 2 also owns installations/register-installation/installation-paths,
// explicit installationId and revision-bound preferredInstallationId imports.
// macOS launch additionally requires runtimeLibrary: an absolute profile-aware
// dylib path. gameDirectory is the selected app's Contents/MacOS directory.
// Optional macOS-only browser (chrome/edge) and browserMode (isolated or
// incognito-test) are explicit launch inputs, never saved catalog selection.
// Launcher clients use API 2 launcher-state (list + sessions + per-profile
// activity: stopped/running/unavailable/ordinary) and launcher-launch (explicit
// id and gameDirectory/installationId, dispatching by catalog kind). State is
// advisory; launch revalidates identity and lifetime exclusions. Neither call
// remembers a selection or infers which game account is signed in.
// macOS launcher-state accepts allGames=true instead of gameDirectory for
// ordinaryActivity across the user's game copies. macOS launcher-launch can
// bind the explicit app choice to the selected profile's expectedRevision.
// launcher-state ensureDefault=true explicitly requests metadata-only Default
// creation when absent. Admission failures remain issues beside healthy profiles;
// archived views cannot request creation.
// API 2 inspect-recovery enumerates damaged/staged and retained entries without
// requiring healthy discovery. repair-catalog requires an explicit action,
// expectedRevision and confirmed=true; original bytes are retained. The
// inspect-preferences / restore-preferences pair uses stopped-profile exclusion
// and an encrypted-file revision, never a session receipt or account projection.
std::string ExecuteCatalogRequest(std::string_view request_utf8);

} // namespace stfc::profiles
