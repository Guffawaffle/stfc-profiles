// Included in the catalog owner's private namespace. Recovery never depends on
// successful discovery and never deletes damaged bytes or invents profile state.
std::string RecoveryEntryId(std::string_view name)
{
  if (ValidId(name)) return std::string(name);
  for (const auto prefix : {".create-", ".default-", ".import-"})
    if (name.starts_with(prefix) && ValidId(name.substr(std::strlen(prefix))))
      return std::string(name.substr(std::strlen(prefix)));
  return {};
}
void RecoveryComponent(std::string_view name)
{
  if (name.empty() || name.size() > 128 || name == "." || name == ".."
      || name.find_first_of("/\\:") != name.npos || Path(name).filename() != Path(name))
    Fail("invalid_path", "Choose one entry returned by recovery inspection.");
}
std::string RecoveryFileObservation(const fs::path& file)
{
  Plain(file, false);
  if (fs::hard_link_count(file) != 1) Fail("invalid_path", "Recovery cannot modify linked files.");
  std::ifstream input(file, std::ios::binary);
  if (!input) Fail("read_failed", "Could not inspect recovery bytes.");
  // A bounded-memory hash chain is an opaque revision, not a package SHA-256.
  // Corrupt files stay retainable even when too large for their normal parser.
  std::array<char, 65536> block{}; std::string digest = Hash("recovery-file-v1"); std::uintmax_t total = 0;
  while (input) {
    input.read(block.data(), block.size()); const auto count = input.gcount();
    if (count) { digest = Hash(digest + std::string(block.data(), static_cast<size_t>(count))); total += count; }
  }
  if (!input.eof()) Fail("read_failed", "Recovery bytes changed or could not be read.");
  return Hash(digest + ":" + std::to_string(total));
}
template<class Tick> std::string RecoveryTickText(Tick ticks)
{
  // libc++ file_clock can use signed 128-bit ticks. Keep every decimal digit
  // without narrowing, including the minimum negative value.
  const bool negative=ticks<0;std::string text;
  do {
    auto digit=static_cast<int>(ticks%10);if(digit<0)digit=-digit;
    text.push_back(static_cast<char>('0'+digit));ticks/=10;
  }while(ticks!=0);
  if(negative)text.push_back('-');std::reverse(text.begin(),text.end());return text;
}
std::string RecoveryRevision(const fs::path& directory)
{
  if (!fs::is_directory(fs::symlink_status(directory))) return RecoveryFileObservation(directory);
  Plain(directory, true);
  std::vector<std::string> inventory;
  for (const auto& item : fs::directory_iterator(directory)) {
    Plain(item.path(), item.is_directory());
    const auto name = Utf8(item.path().filename());
    auto value = name + (item.is_directory() ? ":directory:" : ":file:")
        + RecoveryTickText(fs::last_write_time(item.path()).time_since_epoch().count());
    if (!item.is_directory()) {
      if (fs::hard_link_count(item.path()) != 1) Fail("invalid_path", "Recovery cannot modify linked files.");
      value += ":" + std::to_string(fs::file_size(item.path()));
      if (name == "metadata.json" || name == "recovery.json" || name.starts_with(".write-"))
        value += ":" + RecoveryFileObservation(item.path());
    }
    inventory.push_back(std::move(value));
  }
  std::sort(inventory.begin(), inventory.end());
  std::string text = Utf8(directory) + "\n";
#if _WIN32
  text += ObserveInstallation(directory).identity + "\n";
#else
  struct stat identity{};
  if (lstat(directory.c_str(), &identity) != 0) Fail("invalid_path", "Could not bind the catalog directory identity.");
  text += std::to_string(identity.st_dev) + ":" + std::to_string(identity.st_ino) + "\n";
#endif
  for (const auto& item : inventory) text += item + "\n";
  return Hash(text);
}
void RecoveryPreserveFile(const fs::path& source, const fs::path& destination)
{
  Plain(source, false);
  if (fs::hard_link_count(source) != 1) Fail("invalid_path", "Recovery cannot preserve a linked file.");
  fs::copy_file(source, destination); // No overwrite; the evidence directory is newly reserved.
#if _WIN32
  const auto handle = CreateFileW(destination.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
      FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (handle == INVALID_HANDLE_VALUE) Fail("write_failed", "Could not flush retained recovery bytes.");
  const auto flushed = FlushFileBuffers(handle); CloseHandle(handle);
  if (!flushed) Fail("write_failed", "Could not flush retained recovery bytes.");
#else
  const auto fd = open(destination.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) Fail("write_failed", "Could not flush retained recovery bytes.");
  const auto flushed = fsync(fd); close(fd);
  if (flushed != 0) Fail("write_failed", "Could not flush retained recovery bytes.");
#endif
}
fs::path RecoveryRoot(const fs::path& root, bool create)
{
  const auto directory = root / "recovery";
  if (create) fs::create_directory(directory);
  if (fs::exists(directory)) Plain(directory, true);
  return directory;
}
std::vector<fs::path> RecoveryReceipts(const fs::path& root,std::string_view id)
{
  std::vector<fs::path> paths;
  const auto session=root/"sessions"/(std::string(id)+".json");if(fs::exists(session))paths.push_back(session);
#if __APPLE__
  const auto prefix="browser-"+std::string(id)+"-";
  for(const auto& file:fs::directory_iterator(root/".locks"))if(Utf8(file.path().filename()).starts_with(prefix))paths.push_back(file.path());
#endif
  std::sort(paths.begin(),paths.end());return paths;
}
std::string RecoveryReceiptRevision(const fs::path& root,std::string_view id)
{
  std::string bytes;
  if(!id.empty())for(const auto& path:RecoveryReceipts(root,id))bytes+=Utf8(path)+":"+RecoveryFileObservation(path)+"\n";
  return Hash(bytes);
}
void RetainStaleRecoveryReceipts(const fs::path& root,std::string_view id,const fs::path& history)
{
  // Writer/data exclusions are already held. Observe argv across installations,
  // including unadmitted named children, before treating damaged receipts as stale.
  if(RecoveryProfileRequested(id))Fail("profile_running","Close the requested profile before reconciling its session evidence.");
  const auto session=root/"sessions"/(std::string(id)+".json");
  if(fs::exists(session)) {
    try {
      const auto live=Receipt(root,id,"recovery.receipt.inspect");
      if(!live.is_null()&&live.at("phase")=="pending")Fail("profile_running","A pending profile launch still owns this receipt.");
    } catch(const CatalogError& error) {
      if(error.Code()!="invalid_session"&&error.Code()!="invalid_json"&&error.Code()!="file_too_large")throw;
    } catch(const Json::exception&) {} // Malformed bytes grant no liveness authority.
  }
#if __APPLE__
  const auto prefix="browser-"+std::string(id)+"-";
  for(const auto& path:RecoveryReceipts(root,id))if(path.parent_path()==root/".locks") {
    const auto name=Utf8(path.filename());const auto number=name.substr(prefix.size(),name.size()-prefix.size()-5);
    if(!name.ends_with(".json")||number.empty()||number.find_first_not_of("0123456789")!=number.npos)
      Fail("browser_unobservable","The browser group name cannot be inspected safely.");
    const auto pid=std::stoull(number);if(!pid||pid>INT_MAX)Fail("browser_unobservable","Invalid retained browser group.");
    errno=0;const auto needed=proc_listpids(PROC_PGRP_ONLY,static_cast<uint32_t>(pid),nullptr,0);
    if(needed<0||(!needed&&errno))Fail("browser_unobservable","The browser group cannot be inspected safely.");
    if(needed>0) {
      std::vector<pid_t> members(static_cast<size_t>(needed)/sizeof(pid_t)+32);
      errno=0;const auto observed=proc_listpids(PROC_PGRP_ONLY,static_cast<uint32_t>(pid),members.data(),static_cast<int>(members.size()*sizeof(pid_t)));
      if(observed<0||(!observed&&errno)||observed>=members.size()*sizeof(pid_t))Fail("browser_unobservable","The browser group changed during inspection.");
      for(size_t index=0;index<static_cast<size_t>(observed)/sizeof(pid_t);++index)
        if(members[index]>0)Fail("browser_running","Quit the isolated browser before reconciling its session evidence.");
    }
  }
#endif
  for(const auto& path:RecoveryReceipts(root,id))fs::rename(path,history/path.filename());
}
Json InspectRecoveryEntry(const fs::path& root, std::string_view scope, std::string_view name)
{
  RecoveryComponent(name);
  const bool archived = scope == "archives";
  if (scope != "profiles" && !archived) Fail("invalid_request", "Recovery scope must be profiles or archives.");
  const auto directory = root / scope / name;
  Json result{{"scope", scope}, {"entry", name}, {"healthy", false}, {"actions", Json::array()}, {"candidates", Json::array()}, {"candidateDetails",Json::array()}};
  const auto id = RecoveryEntryId(name);
  result["id"] = id;
  result["revision"] = Hash(RecoveryRevision(directory)+RecoveryReceiptRevision(root,id));
  if(!id.empty()&&!RecoveryReceipts(root,id).empty())result["actions"].push_back("retain-stale-receipts");
  try {
    const auto entry = Load(root, id, archived, false, directory);
    result["healthy"] = true; result["name"] = entry.public_data.at("name");
  } catch (const std::exception& error) { result["problem"] = error.what(); }
  bool valid_primary = false;
  if (!id.empty() && fs::is_directory(fs::symlink_status(directory))) {
    try {
      const auto entry = Load(root, id, archived, true, directory);
      result["name"] = entry.public_data.at("name"); valid_primary = true;
    } catch (...) {}
    bool pending = false;
    for (const auto& item : fs::directory_iterator(directory)) {
      const auto candidate = Utf8(item.path().filename());
      if (!candidate.starts_with(".write-")) continue;
      pending = true;
      try {
        const auto inspected=Load(root, id, archived, true, directory, Read(item.path()));
        result["candidates"].push_back(candidate);
        result["candidateDetails"].push_back({{"file",candidate},{"name",inspected.public_data.at("name")},
            {"kind",inspected.public_data.at("kind")},{"revision",inspected.revision.substr(0,12)}});
      } catch (...) {} // Invalid candidates remain retained evidence, never empty state.
    }
    if (pending && valid_primary) result["actions"].push_back("keep-current");
    if (!result["candidates"].empty()) result["actions"].push_back("restore-metadata");
    if (valid_primary && !ValidId(name)) {
      const auto metadata = Parse(Read(directory / "metadata.json"));
      if ((name.starts_with(".default-") && WindowsUser(metadata))
          || (name.starts_with(".create-") && !WindowsUser(metadata))
          || (name.starts_with(".import-") && !WindowsUser(metadata) && metadata.value("preferencesInitialized",false)))
        result["actions"].push_back("complete-creation");
    }
  }
  // Even malformed metadata can be preserved outside the enumerated catalog.
  result["actions"].push_back("quarantine");
  return result;
}
Json InspectCatalogRecovery(const fs::path& root)
{
  Json entries = Json::array(), retained = Json::array();
  for (const auto scope : {"profiles", "archives"}) for (const auto& item : fs::directory_iterator(root / scope)) {
    if (FinderMetadata(item.path())) continue;
    try { entries.push_back(InspectRecoveryEntry(root, scope, Utf8(item.path().filename()))); }
    catch (const std::exception& error) {
      entries.push_back({{"scope", scope}, {"entry", Utf8(item.path().filename())}, {"problem", error.what()}, {"actions", Json::array()}});
    }
  }
  const auto history = RecoveryRoot(root, false);
  if (fs::exists(history)) for (const auto& item : fs::directory_iterator(history)) {
    try {
      const auto key = Utf8(item.path().filename()); ValidateId(key);
      const auto record = Parse(Read(item.path() / "recovery.json"));
      if (record.value("action", std::string{}) != "quarantine" || !fs::exists(item.path() / "entry")) continue;
      auto value = record; value["recoveryId"] = key;
      value["revision"] = Hash(RecoveryRevision(item.path()) + RecoveryRevision(item.path() / "entry"));
      retained.push_back(std::move(value));
    } catch (const std::exception& error) { retained.push_back({{"problem", error.what()}}); }
  }
  return {{"apiVersion", 2}, {"ok", true}, {"entries", entries}, {"retained", retained}};
}
Json RepairCatalog(const fs::path& root, const Json& request)
{
  if (!request.value("confirmed", false)) Fail("confirmation_required", "Review and explicitly confirm this recovery action.");
  const auto action = request.at("action").get<std::string>();
  const auto expected = request.at("expectedRevision").get<std::string>();
  if (action == "restore-entry") {
    const auto key = request.at("recoveryId").get<std::string>(); ValidateId(key);
    const auto history = RecoveryRoot(root, false) / key;
    Plain(history, true);
    const auto record = Parse(Read(history / "recovery.json"));
    if (record.value("action", std::string{}) != "quarantine") Fail("invalid_request", "This record is not a retained catalog entry.");
    const auto scope = record.at("scope").get<std::string>(), name = record.at("entry").get<std::string>();
    if (scope != "profiles" && scope != "archives") Fail("invalid_request", "Invalid retained catalog scope.");
    RecoveryComponent(name); const auto id = RecoveryEntryId(name);
    std::unique_ptr<Lock> writer, data;
    if (!id.empty()) {
      writer = std::make_unique<Lock>(root / ".locks" / (id + ".lock"), false);
      data = std::make_unique<Lock>(root / ".locks" / (id + ".data.lock"), false);
      RecoveryInactive(root, id);
      if (fs::exists(root / "profiles" / id) || fs::exists(root / "archives" / id))
        Fail("duplicate_id", "This profile ID is already present. Retained data was left untouched.");
    }
    if (Hash(RecoveryRevision(history) + RecoveryRevision(history / "entry")) != expected)
      Fail("stale_revision", "Retained data changed; inspect recovery again.");
    const auto destination = root / scope / name;
    if (fs::exists(destination)) Fail("destination_exists", "The original catalog location is occupied.");
    fs::rename(history / "entry", destination);
    return {{"apiVersion", 2}, {"ok", true}, {"restored", true}};
  }
  const auto scope = request.at("scope").get<std::string>(), name = request.at("entry").get<std::string>();
  RecoveryComponent(name); const auto id = RecoveryEntryId(name);
  std::unique_ptr<Lock> writer, data;
  if (!id.empty()) {
    writer = std::make_unique<Lock>(root / ".locks" / (id + ".lock"), false);
    data = std::make_unique<Lock>(root / ".locks" / (id + ".data.lock"), false);
    if(action!="retain-stale-receipts")RecoveryInactive(root, id);
  }
  const auto observed = InspectRecoveryEntry(root, scope, name);
  if (observed.at("revision") != expected) Fail("stale_revision", "The catalog entry changed; inspect recovery again.");
  if (std::find(observed.at("actions").begin(), observed.at("actions").end(), action) == observed.at("actions").end())
    Fail("invalid_request", "This recovery action is not available for the observed entry.");
  const auto directory = root / scope / name;
  if (action == "complete-creation") {
    const auto destination = root / "profiles" / id;
    if (scope != "profiles" || fs::exists(destination) || fs::exists(root / "archives" / id))
      Fail("duplicate_id", "The staged profile identity cannot be published here.");
    if (name.starts_with(".default-")) {
      for (const auto& value : Discover(root, false, 2).at("profiles"))
        if (value.at("kind") == "windows-user") Fail("duplicate_default", "Default is already registered; retain this staged descriptor.");
    }
    (void)Load(root, id, false, false, directory);
    if(name.starts_with(".import-"))ProfilePrefsStore::ValidateImported(directory,id);
    fs::rename(directory, destination);
    return {{"apiVersion", 2}, {"ok", true}, {"profile", Load(root, id, false).public_data}};
  }
  const auto history = RecoveryRoot(root, true) / NewId(); fs::create_directory(history);
  Atomic(history / "recovery.json", Json{{"schemaVersion", 1}, {"action", action}, {"scope", scope},
      {"entry", name}, {"beforeRevision", expected}}.dump(2) + "\n");
  if(action=="retain-stale-receipts")RetainStaleRecoveryReceipts(root,id,history);
  else if (action == "quarantine") fs::rename(directory, history / "entry");
  else {
    if (fs::exists(directory / "metadata.json")) RecoveryPreserveFile(directory / "metadata.json", history / "metadata.json");
    if (action == "restore-metadata") {
      const auto candidate = request.at("candidate").get<std::string>();
      if (std::find(observed.at("candidates").begin(), observed.at("candidates").end(), candidate) == observed.at("candidates").end())
        Fail("invalid_request", "Choose a validated metadata candidate from recovery inspection.");
      const auto raw = Read(directory / candidate); (void)Load(root, id, scope == "archives", true, directory, raw);
      Atomic(directory / "metadata.json", raw);
    }
    std::vector<fs::path> pending;
    for (const auto& item : fs::directory_iterator(directory)) if (Utf8(item.path().filename()).starts_with(".write-")) pending.push_back(item.path());
    for (const auto& path : pending) fs::rename(path, history / path.filename());
  }
  return {{"apiVersion", 2}, {"ok", true}, {"repaired", true}, {"preservedAt", Utf8(history)}};
}
