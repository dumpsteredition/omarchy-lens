#!/usr/bin/env bash
# One foreground helper, owned by the Omarchy shell service. It loads Lens once,
# then blocks on stdin until the service exits; EOF/TERM unloads only the exact
# module path this helper successfully loaded or recovered from its own marker.
set -uo pipefail

ABI_VERSION=''
ABI_COMMIT=''
readonly MODULE_NAME='omarchy-lens'
readonly MODULE_DESCRIPTION='Lens native window-density service'

issue() { printf 'Lens: %s\n' "$*" >&2; }
status() { printf 'STATUS %s\n' "$1"; }

helper_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P) || exit 1
plugin_dir=$(cd -- "$helper_dir/.." && pwd -P) || exit 1
if [[ $plugin_dir == *$'\n'* ]]; then
  issue 'Plugin paths containing a newline are unsupported; move the plugin to a normal path.'
  exit 1
fi

mode=${1:-}
session_token=''
stop_token=''
case "$mode:$#" in
  --session:2)
    session_token=${2:-}
    if [[ ! $session_token =~ ^[0-9a-f]{32}$ ]]; then
      issue 'The Lens service supplied an invalid session token.'
      exit 2
    fi
    ;;
  --stop:2)
    stop_token=${2:-}
    if [[ ! $stop_token =~ ^[0-9a-f]{32}$ ]]; then
      issue 'The Lens service supplied an invalid stop token.'
      exit 2
    fi
    ;;
  *)
    issue 'This helper is managed by the Omarchy Lens service; do not run it manually.'
    exit 2
    ;;
esac

instance=${HYPRLAND_INSTANCE_SIGNATURE:-}
if [[ ! $instance =~ ^[A-Za-z0-9][A-Za-z0-9._-]*$ ]]; then
  issue 'No valid HYPRLAND_INSTANCE_SIGNATURE was inherited from the Omarchy shell; refusing to guess a compositor.'
  exit 1
fi

# Capture executable paths once. No command string is evaluated and every
# compositor request below receives the current signature as an argv value.
find_bin() { type -P -- "$1" 2>/dev/null || true; }
HYPRCTL_BIN=$(find_bin hyprctl)
JQ_BIN=$(find_bin jq)
GREP_BIN=$(find_bin grep)
FIND_BIN=$(find_bin find)
SORT_BIN=$(find_bin sort)
XARGS_BIN=$(find_bin xargs)
SHA256_BIN=$(find_bin sha256sum)
REALPATH_BIN=$(find_bin realpath)
FLOCK_BIN=$(find_bin flock)
STAT_BIN=$(find_bin stat)
ID_BIN=$(find_bin id)
MKDIR_BIN=$(find_bin mkdir)
MV_BIN=$(find_bin mv)
RM_BIN=$(find_bin rm)
CHMOD_BIN=$(find_bin chmod)
CUT_BIN=$(find_bin cut)

for required in HYPRCTL_BIN JQ_BIN GREP_BIN FIND_BIN SORT_BIN XARGS_BIN SHA256_BIN REALPATH_BIN FLOCK_BIN STAT_BIN ID_BIN MKDIR_BIN MV_BIN RM_BIN CHMOD_BIN CUT_BIN; do
  if [[ -z ${!required} ]]; then
    issue "Required user command is missing: ${required%_BIN}. Install it through your normal system setup, then re-enable Lens. Lens does not install packages."
    exit 1
  fi
done

hypr() { "$HYPRCTL_BIN" --instance "$instance" "$@"; }

version_report_matches_pair() {
  local output=$1
  local version=$2
  local commit=$3
  case "$version:$commit" in
    '0.56.2:efb50993780079460b0cbed1363e2166a2de1d9f')
      [[ $output == "Hyprland 0.56.2 built from branch "?* && $output == *" at commit efb50993780079460b0cbed1363e2166a2de1d9f"[[:space:]]* ]]
      ;;
    '0.57.2:11cbc6c577b84ffb1edf4df3fc5b6128c3ae6947')
      [[ $output == "Hyprland 0.57.2 built from branch "?* && $output == *" at commit 11cbc6c577b84ffb1edf4df3fc5b6128c3ae6947"[[:space:]]* ]]
      ;;
    *)
      return 2
      ;;
  esac
}

select_abi() {
  local output=''
  if ! output=$(hypr version 2>&1); then
    issue "Cannot query the current Hyprland instance '$instance'. Lens will not use another instance. Check that Omarchy shell and Hyprland are in the same running session. Details: $output"
    return 1
  fi
  if version_report_matches_pair "$output" '0.56.2' 'efb50993780079460b0cbed1363e2166a2de1d9f'; then
    ABI_VERSION='0.56.2'
    ABI_COMMIT='efb50993780079460b0cbed1363e2166a2de1d9f'
    return 0
  fi
  if version_report_matches_pair "$output" '0.57.2' '11cbc6c577b84ffb1edf4df3fc5b6128c3ae6947'; then
    ABI_VERSION='0.57.2'
    ABI_COMMIT='11cbc6c577b84ffb1edf4df3fc5b6128c3ae6947'
    return 0
  fi
  issue "The running compositor has an unsupported or mismatched Hyprland version/commit pair. Supported pairs: 0.56.2/efb50993780079460b0cbed1363e2166a2de1d9f and 0.57.2/11cbc6c577b84ffb1edf4df3fc5b6128c3ae6947. Reported version: $output"
  return 1
}

qualified_running_instance() {
  local output=''
  if ! output=$(hypr version 2>&1); then
    issue "Cannot query the current Hyprland instance '$instance'. Lens will not use another instance. Check that Omarchy shell and Hyprland are in the same running session. Details: $output"
    return 1
  fi
  if ! version_report_matches_pair "$output" "$ABI_VERSION" "$ABI_COMMIT"; then
    issue "The running compositor no longer matches selected Hyprland ABI $ABI_VERSION ($ABI_COMMIT). Lens will not use another instance. Reported version: $output"
    return 1
  fi
  return 0
}

if ! select_abi; then
  exit 1
fi

plugin_json=''
plugin_count=0
refresh_plugin_list() {
  local output=''
  if ! output=$(hypr -j plugin list 2>&1); then
    issue "Could not read the loaded plugin list from Hyprland instance '$instance': $output"
    return 1
  fi
  if ! printf '%s\n' "$output" | "$JQ_BIN" -e 'type == "array"' >/dev/null 2>&1; then
    issue 'Hyprland returned an invalid plugin list; Lens will not load or unload anything.'
    return 1
  fi
  plugin_json=$output
  if ! plugin_count=$(printf '%s\n' "$plugin_json" | "$JQ_BIN" --arg name "$MODULE_NAME" '[.[] | select(.name == $name)] | length' 2>/dev/null); then
    issue 'Could not inspect Hyprland plugin metadata; Lens will not load or unload anything.'
    return 1
  fi
  [[ $plugin_count =~ ^[0-9]+$ ]] || {
    issue 'Hyprland returned an invalid Lens plugin count.'
    return 1
  }
  return 0
}

cache_base=''
cache_root=''
module_root=''
state_dir=''
state_file=''
module_path=''
source_hash=''
owned_path=''
cleanup_done=0

choose_cache_root() {
  local home=${HOME:-}
  local cache_home=${XDG_CACHE_HOME:-}
  local candidate=''
  if [[ -z $home || $home != /* || $home == *$'\n'* ]]; then
    issue 'HOME must be an absolute user path so Lens can use a private cache.'
    return 1
  fi
  if [[ -n $cache_home && $cache_home == /* ]]; then
    cache_base=$cache_home
  else
    cache_base=$home/.cache
  fi
  candidate=$cache_base/omarchy-lens
  if [[ $candidate == *$'\n'* ]]; then
    issue 'Cache paths containing a newline are unsupported; choose a normal XDG_CACHE_HOME.'
    return 1
  fi
  if ! cache_root=$("$REALPATH_BIN" -m -- "$candidate" 2>/dev/null); then
    issue 'Could not resolve the user cache directory for Lens.'
    return 1
  fi
  case "$cache_root/" in
    "$plugin_dir/"*)
      candidate=$home/.cache/omarchy-lens
      if ! cache_root=$("$REALPATH_BIN" -m -- "$candidate" 2>/dev/null); then
        issue 'Could not resolve HOME/.cache for Lens.'
        return 1
      fi
      case "$cache_root/" in
        "$plugin_dir/"*)
          issue 'Lens cache must be outside the installed plugin directory; set XDG_CACHE_HOME to a user cache path.'
          return 1
          ;;
      esac
      ;;
  esac
  case "$cache_root/" in
    "$plugin_dir/"*)
      issue 'Lens cache must be outside the installed plugin directory.'
      return 1
      ;;
  esac
  return 0
}

source_digest() {
  local result=''
  [[ -d $plugin_dir/native && ! -L $plugin_dir/native ]] || {
    issue 'The native/ source directory is missing; reinstall the complete Lens plugin before enabling it.'
    return 1
  }
  if [[ ! -f $plugin_dir/native/Makefile || -L $plugin_dir/native/Makefile ]]; then
    issue 'native/Makefile is missing or unsafe. Lens requires the distributed native Makefile and will not fetch or install build tools.'
    return 1
  fi
  if [[ -n $("$FIND_BIN" "$plugin_dir/native" -type l -print -quit 2>/dev/null) ]]; then
    issue 'Symlinks are not allowed in native/; restore the distributed source files before enabling Lens.'
    return 1
  fi
  if ! result=$(cd -- "$plugin_dir/native" && "$FIND_BIN" . -type f -print0 | LC_ALL=C "$SORT_BIN" -z | "$XARGS_BIN" -0 -r "$SHA256_BIN" | "$SHA256_BIN" | "$CUT_BIN" -d ' ' -f 1); then
    issue 'Could not fingerprint the distributed native sources.'
    return 1
  fi
  if [[ ! $result =~ ^[0-9a-f]{64}$ ]]; then
    issue 'Could not create a stable fingerprint for the distributed native sources.'
    return 1
  fi
  source_hash=$result
  return 0
}

cache_valid() {
  local digest_line=''
  local actual=''
  [[ -f $module_path && ! -L $module_path && -s $module_path ]] || return 1
  [[ -f $module_path.sha256 && ! -L $module_path.sha256 ]] || return 1
  IFS= read -r digest_line < "$module_path.sha256" || return 1
  [[ $digest_line =~ ^[0-9a-f]{64}$ ]] || return 1
  actual=$("$SHA256_BIN" "$module_path" 2>/dev/null) || return 1
  actual=${actual%% *}
  [[ $actual == "$digest_line" ]]
}

prepare_cache_dirs() {
  local uid=''
  umask 077
  if ! "$MKDIR_BIN" -p -- "$cache_root/sessions/$instance" "$module_root"; then
    issue "Could not create Lens's user cache at '$cache_root'. Check ownership and free space."
    return 1
  fi
  state_dir=$cache_root/sessions/$instance
  state_file=$state_dir/owned-module
  if [[ -L $state_dir || -L $module_root ]]; then
    issue 'A Lens cache directory is a symlink; refusing to use it. Remove the unsafe cache entry and re-enable Lens.'
    return 1
  fi
  local resolved_state=''
  local resolved_module=''
  resolved_state=$("$REALPATH_BIN" -m -- "$state_dir" 2>/dev/null) || return 1
  resolved_module=$("$REALPATH_BIN" -m -- "$module_root" 2>/dev/null) || return 1
  if [[ $resolved_state != "$state_dir" || $resolved_module != "$module_root" ]]; then
    issue 'A parent of the Lens cache directory is a symlink; refusing to write through it.'
    return 1
  fi
  uid=$("$ID_BIN" -u) || return 1
  if [[ $("$STAT_BIN" -c '%u' -- "$state_dir" 2>/dev/null) != "$uid" ||
        $("$STAT_BIN" -c '%u' -- "$module_root" 2>/dev/null) != "$uid" ]]; then
    issue 'A Lens cache directory is not owned by the current user; fix its ownership before enabling Lens.'
    return 1
  fi
  return 0
}

saved_abi=''
saved_path=''
saved_session_token=''
saved_state=0
read_state() {
  local uid=''
  local extra=''
  saved_abi=''
  saved_path=''
  saved_session_token=''
  saved_state=0
  [[ -e $state_file || -L $state_file ]] || return 0
  if [[ -L $state_file || ! -f $state_file ]]; then
    issue 'Lens ownership marker is not a regular file; refusing to touch any loaded plugin.'
    return 1
  fi
  uid=$("$ID_BIN" -u) || return 1
  if [[ $("$STAT_BIN" -c '%u' -- "$state_file" 2>/dev/null) != "$uid" ]]; then
    issue 'Lens ownership marker is not owned by the current user; refusing to use it.'
    return 1
  fi
  {
    IFS= read -r saved_abi || return 1
    IFS= read -r saved_path || return 1
    if IFS= read -r saved_session_token; then
      if [[ ! $saved_session_token =~ ^[0-9a-f]{32}$ ]]; then
        issue 'Lens ownership marker has an invalid session token; refusing to use it.'
        return 1
      fi
    fi
    if IFS= read -r extra; then
      issue 'Lens ownership marker has unexpected data; refusing to use it.'
      return 1
    fi
  } < "$state_file"
  if [[ ! $saved_abi =~ ^[0-9a-f]{40}$ ]]; then
    issue 'Lens ownership marker has an invalid ABI; refusing to use it.'
    return 1
  fi
  case "$saved_path" in
    "$cache_root/modules/$saved_abi"/lens-*.so) ;;
    *)
      issue 'Lens ownership marker points outside the Lens module cache; refusing to unload it.'
      return 1
      ;;
  esac
  local saved_name=${saved_path##*/}
  if [[ ! $saved_name =~ ^lens-[0-9a-f]{64}\.so$ ]]; then
    issue 'Lens ownership marker has an invalid module path; refusing to unload it.'
    return 1
  fi
  saved_state=1
  return 0
}

write_state() {
  local temporary=$state_file.tmp.$BASHPID
  if [[ -L $state_file ]]; then
    issue 'Lens ownership marker became a symlink; refusing to overwrite it.'
    return 1
  fi
  if ! printf '%s\n%s\n%s\n' "$ABI_COMMIT" "$owned_path" "$session_token" > "$temporary" ||
     ! "$CHMOD_BIN" 600 -- "$temporary" ||
     ! "$MV_BIN" -f -- "$temporary" "$state_file"; then
    "$RM_BIN" -f -- "$temporary" 2>/dev/null || true
    issue 'Could not save Lens module ownership in the user cache; Lens will roll back its exact load attempt.'
    return 1
  fi
  return 0
}

clear_state() {
  if [[ -L $state_file ]]; then
    issue 'Lens ownership marker became a symlink; leaving it untouched.'
    return 1
  fi
  "$RM_BIN" -f -- "$state_file" || {
    issue 'Could not clear Lens ownership marker; check the user cache permissions.'
    return 1
  }
  saved_state=0
  saved_path=''
  return 0
}

qualified_build_dependencies() {
  local pkg_bin=''
  local make_bin=''
  local cxx_bin=''
  local version=''
  local prefix=''
  local header=''
  case "$ABI_VERSION:$ABI_COMMIT" in
    '0.56.2:efb50993780079460b0cbed1363e2166a2de1d9f'|'0.57.2:11cbc6c577b84ffb1edf4df3fc5b6128c3ae6947') ;;
    *)
      issue 'No supported Hyprland ABI pair was selected before native compilation.'
      return 1
      ;;
  esac
  pkg_bin=$(find_bin pkg-config)
  make_bin=$(find_bin make)
  cxx_bin=$(find_bin c++)
  if [[ -z $pkg_bin || -z $make_bin || -z $cxx_bin ]]; then
    issue 'A cache miss requires make, pkg-config, and c++; install the matching Hyprland development headers through your normal system setup, then re-enable Lens. Lens does not install packages.'
    return 1
  fi
  if ! version=$("$pkg_bin" --modversion hyprland 2>&1) || [[ $version != "$ABI_VERSION" ]]; then
    issue "pkg-config hyprland must report exactly $ABI_VERSION before Lens can compile. Reported: ${version//$'\n'/; }"
    return 1
  fi
  if ! prefix=$("$pkg_bin" --variable=prefix hyprland 2>&1) || [[ $prefix != /* || $prefix == *$'\n'* ]]; then
    issue 'pkg-config could not provide an absolute Hyprland include prefix; install matching development headers and re-enable Lens.'
    return 1
  fi
  header=$prefix/hyprland/src/version.h
  if [[ ! -f $header || -L $header ]] ||
     ! "$GREP_BIN" -Eq "^#define[[:space:]]+GIT_COMMIT_HASH[[:space:]]+\"$ABI_COMMIT\"$" "$header"; then
    issue "Installed Hyprland headers do not match ABI commit $ABI_COMMIT (expected $header). Lens will not compile against mismatched headers."
    return 1
  fi
  MAKE_BIN=$make_bin
  return 0
}

build_module() {
  local build_lock=$module_root/build.lock
  local build_fd
  local temporary=$module_path.tmp.$BASHPID
  local digest_record=''
  local digest=''
  local digest_tmp=$module_path.sha256.tmp.$BASHPID

  if ! exec {build_fd}>"$build_lock"; then
    issue 'Could not open the Lens module cache build lock.'
    return 1
  fi
  if ! "$FLOCK_BIN" -x "$build_fd"; then
    exec {build_fd}>&-
    issue 'Could not lock the Lens module cache.'
    return 1
  fi
  if cache_valid; then
    exec {build_fd}>&-
    return 0
  fi
  if [[ -L $module_path || -L $module_path.sha256 ]]; then
    exec {build_fd}>&-
    issue 'A Lens cache artifact is a symlink; refusing to overwrite it.'
    return 1
  fi
  if ! qualified_build_dependencies; then
    exec {build_fd}>&-
    return 1
  fi
  "$RM_BIN" -f -- "$module_path" "$module_path.sha256"
  if [[ -e $temporary || -L $temporary || -e $digest_tmp || -L $digest_tmp ]]; then
    exec {build_fd}>&-
    issue 'A temporary Lens build output already exists; refusing to overwrite it.'
    return 1
  fi
  if ! "$MAKE_BIN" -C "$plugin_dir/native" "ABI_VERSION=$ABI_VERSION" "ABI_COMMIT=$ABI_COMMIT" "OUT=$temporary"; then
    "$RM_BIN" -f -- "$temporary" "$digest_tmp"
    exec {build_fd}>&-
    issue 'Native compilation failed. Check that the installed Hyprland headers, compiler, make, and pkg-config all match the running ABI.'
    return 1
  fi
  if [[ ! -f $temporary || -L $temporary || ! -s $temporary ]]; then
    "$RM_BIN" -f -- "$temporary" "$digest_tmp"
    exec {build_fd}>&-
    issue 'The native Makefile did not produce a non-empty shared object at OUT; see the build output and fix the native sources.'
    return 1
  fi
  digest_record=$("$SHA256_BIN" "$temporary") || {
    "$RM_BIN" -f -- "$temporary" "$digest_tmp"
    exec {build_fd}>&-
    issue 'Could not verify the compiled Lens module checksum.'
    return 1
  }
  digest=${digest_record%% *}
  if [[ ! $digest =~ ^[0-9a-f]{64}$ ]] ||
     ! printf '%s\n' "$digest" > "$digest_tmp" ||
     ! "$CHMOD_BIN" 600 -- "$digest_tmp" ||
     ! "$MV_BIN" -f -- "$temporary" "$module_path" ||
     ! "$MV_BIN" -f -- "$digest_tmp" "$module_path.sha256"; then
    "$RM_BIN" -f -- "$temporary" "$digest_tmp"
    exec {build_fd}>&-
    issue 'Could not safely commit the compiled Lens module into the user cache.'
    return 1
  fi
  exec {build_fd}>&-
  return 0
}

unload_owned() {
  local output=''
  local code=0
  local target=$owned_path
  [[ -n $target ]] || return 0
  if ! qualified_running_instance; then
    issue "Lens ownership marker is retained for '$target'; the current compositor is not qualified, so Lens will not issue an unload request."
    return 1
  fi
  if ! refresh_plugin_list; then
    issue "Lens ownership marker is retained for '$target' because plugin ownership could not be checked."
    return 1
  fi
  if (( plugin_count == 0 )); then
    clear_state || return 1
    owned_path=''
    status inactive
    return 0
  fi
  output=$(hypr plugin unload "$target" 2>&1) || code=$?
  if (( code == 0 )) && [[ $output == 'ok' ]]; then
    if ! refresh_plugin_list; then
      clear_state || return 1
      owned_path=''
      status unknown
      return 1
    fi
    clear_state || return 1
    owned_path=''
    if (( plugin_count == 0 )); then
      status inactive
      return 0
    fi
    issue 'Unloaded the owned Lens path, but another plugin also reports the name omarchy-lens; it was left untouched.'
    status conflict
    return 1
  fi
  if [[ $output == 'plugin not loaded' ]]; then
    clear_state || return 1
    owned_path=''
    if refresh_plugin_list && (( plugin_count > 0 )); then
      issue 'The owned Lens path was already absent; a separately loaded plugin reports the same name and was left untouched.'
      status conflict
    else
      status inactive
    fi
    return 0
  fi
  issue "Could not unload the owned Lens path '$target' (return code $code): ${output//$'\n'/; }. Ownership is retained for safe cleanup."
  return 1
}

cleanup() {
  local rc=$?
  (( cleanup_done )) && return "$rc"
  cleanup_done=1
  if [[ -n $owned_path ]]; then
    unload_owned || true
  fi
  return "$rc"
}

handle_signal() { exit 0; }
trap cleanup EXIT
trap handle_signal HUP INT TERM

main() {
  local source_result=''
  local cache_valid_now=0
  local uid=''
  local lock_fd
  local build_bin=''
  local load_output=''
  local load_rc=0

  if ! qualified_running_instance; then return 1; fi
  if ! source_digest; then return 1; fi
  if ! choose_cache_root; then return 1; fi
  module_root=$cache_root/modules/$ABI_COMMIT
  module_path=$module_root/lens-$source_hash.so
  if ! prepare_cache_dirs; then return 1; fi

  if ! exec {lock_fd}>"$state_dir/supervisor.lock"; then
    issue 'Could not open the Lens per-session lock.'
    return 1
  fi
  if ! "$FLOCK_BIN" -x "$lock_fd"; then
    exec {lock_fd}>&-
    issue 'Could not lock the Lens per-session supervisor.'
    return 1
  fi

  if ! refresh_plugin_list; then return 1; fi
  if ! read_state; then return 1; fi
  if (( saved_state )); then
    if [[ $saved_abi != "$ABI_COMMIT" ]]; then
      issue "A previous Lens ownership marker belongs to ABI $saved_abi, not $ABI_COMMIT. No plugin was loaded or unloaded; inspect the current scoped Hyprland plugin list before clearing '$state_file'."
      return 1
    fi
    if (( plugin_count > 0 )); then
      owned_path=$saved_path
      if [[ $saved_path == "$module_path" ]] && cache_valid; then
        if (( plugin_count == 1 )); then
          if ! write_state; then return 1; fi
          status active
          session_loop
          return 0
        fi
        issue 'Multiple loaded modules report name omarchy-lens; Lens will not guess which one is active.'
        return 1
      fi
      if ! unload_owned; then
        issue 'Could not safely unload the previous Lens module before switching source versions.'
        return 1
      fi
      if ! refresh_plugin_list; then return 1; fi
      if (( plugin_count > 0 )); then
        issue 'A separately loaded module still reports name omarchy-lens; it was left untouched and Lens will not load a duplicate.'
        return 1
      fi
    else
      owned_path=$saved_path
      if ! unload_owned; then return 1; fi
    fi
  elif (( plugin_count > 0 )); then
    issue 'A plugin named omarchy-lens is already loaded without a Lens ownership marker. It was left untouched; remove or identify that module before enabling Lens.'
    return 1
  fi

  if ! build_module; then return 1; fi
  load_output=$(hypr plugin load "$module_path" 2>&1) || load_rc=$?
  if (( load_rc != 0 )) || [[ $load_output != 'ok' ]]; then
    issue "Hyprland rejected the exact Lens module path (return code $load_rc): ${load_output//$'\n'/; }. Lens did not claim ownership or retry."
    return 1
  fi
  owned_path=$module_path
  if ! write_state; then return 1; fi
  if ! refresh_plugin_list; then return 1; fi
  if (( plugin_count != 1 )); then
    issue "Hyprland accepted the load request, but its plugin list reports $plugin_count modules named omarchy-lens; Lens is rolling back only the exact path it just loaded."
    return 1
  fi
  status active
  session_loop
  return 0
}

session_loop() {
  local request=''
  while IFS= read -r request; do
    case "$request" in
      status)
        if ! qualified_running_instance; then
          status incompatible
        elif ! refresh_plugin_list; then
          status unknown
        elif [[ -z $owned_path ]]; then
          if (( plugin_count == 0 )); then status inactive; else status foreign; fi
        elif (( plugin_count == 1 )); then
          status active
        elif (( plugin_count == 0 )); then
          status inactive
        else
          status conflict
        fi
        ;;
      stop) return 0 ;;
      '') ;;
      *) issue 'Ignoring an unsupported internal service request.' ;;
    esac
  done
}

stop_main() {
  local lock_fd
  if ! choose_cache_root; then return 1; fi
  module_root=$cache_root/modules/$ABI_COMMIT
  if ! prepare_cache_dirs; then return 1; fi
  if ! exec {lock_fd}>"$state_dir/supervisor.lock"; then
    issue 'Could not open the Lens per-session lock for disable cleanup.'
    return 1
  fi
  if ! "$FLOCK_BIN" -x "$lock_fd"; then
    exec {lock_fd}>&-
    issue 'Could not lock the Lens per-session supervisor for disable cleanup.'
    return 1
  fi
  if ! read_state; then return 1; fi
  if (( ! saved_state )); then
    status inactive
    return 0
  fi
  if [[ $saved_abi != "$ABI_COMMIT" ]]; then
    issue "Lens ownership marker belongs to ABI $saved_abi, not $ABI_COMMIT; no plugin was unloaded."
    return 1
  fi
  if [[ -n $saved_session_token && $saved_session_token != "$stop_token" ]]; then
    status superseded
    return 0
  fi
  owned_path=$saved_path
  unload_owned
}

if [[ $mode == '--stop' ]]; then
  stop_main
else
  main
fi
exit $?
