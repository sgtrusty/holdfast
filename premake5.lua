-- premake5.lua — build configuration for holdfast
--
-- Replaces CMakeLists.txt. Invoked by the `build` stage in predep.toml
-- (which runs `premake5 gmake && make config=<cfg>`), and can also be used
-- directly:  premake5 gmake && make config=release -j$(nproc)
--
-- The output layout mirrors the previous CMake build:
--   bin/holdfast        — the main executable
--   bin/holdfast_tests  — the unit-test binary (drives `predep test`)
--   bin/holdfast_core.a — static library shared by both
--
-- Hardening flags match the old CMake target exactly:
--   -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion
--   -fstack-protector-strong ; -D_FORTIFY_SOURCE=2 in release ;
--   -Wl,-z,relro,-z,now on the executables ; pthread.
-- "Zero warnings is the bar": -Werror is ON by default. Disable with
--   HOLDFAST_WERROR=OFF predep        (or: premake5 gmake --no-werror)

workspace("holdfast")
  configurations({ "release", "debug" })

newoption {
  trigger = "no-werror",
  description = "Do not treat warnings as errors (override the project default of -Werror)",
}

-- The project's bar is "zero warnings". -Werror is ON unless explicitly off.
local werror = true
local env = os.getenv("HOLDFAST_WERROR")
if env == "OFF" or env == "0" or env == "off" then
  werror = false
end
if _OPTIONS["no-werror"] then
  werror = false
end

-- The default seccomp filter needs libseccomp (libseccomp-dev / libseccomp-devel). It is ON by default;
-- without it, profiles that keep the default `seccomp = default` refuse to start (fail closed).
--   HOLDFAST_SECCOMP=OFF predep       (or: premake5 gmake --no-seccomp)
newoption {
  trigger = "no-seccomp",
  description = "Build without libseccomp (the default seccomp filter becomes unavailable)",
}
local seccomp = true
local senv = os.getenv("HOLDFAST_SECCOMP")
if senv == "OFF" or senv == "0" or senv == "off" then
  seccomp = false
end
if _OPTIONS["no-seccomp"] then
  seccomp = false
end

-- PARANOID_SSH: opt-in hardening. Every ssh key (a name, ~/ or absolute path, --ssh-key or rules file) must resolve
-- inside $HOLDFAST_SSH_KEYS, which becomes mandatory. Off by default.
--   HOLDFAST_PARANOID_SSH=ON predep   (or: premake5 gmake --paranoid-ssh)
newoption {
  trigger = "paranoid-ssh",
  description = "Jail ssh keys: they must live inside $HOLDFAST_SSH_KEYS (no other paths, no ../)",
}
local paranoid_ssh = false
local penv = os.getenv("HOLDFAST_PARANOID_SSH")
if penv == "ON" or penv == "1" or penv == "on" then
  paranoid_ssh = true
end
if _OPTIONS["paranoid-ssh"] then
  paranoid_ssh = true
end

-- Shared, project-wide compiler settings (mirrors CMake target_compile_options
-- on holdfast_core, which were PUBLIC).
local WARN = {
  "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Wconversion",
  "-Wno-sign-conversion", "-fstack-protector-strong",
}

-- HOLDFAST_SHARE_DIR is the install prefix (see [install] in predep.toml): the shipped data is read from
-- <prefix>/data. The binary also looks next to itself first, so a checkout works without installing.
local SHARED_DEFINES = {
  'HOLDFAST_VERSION="0.1.0"',
  'HOLDFAST_SHARE_DIR="/opt/holdfast"',
}
if seccomp then
  table.insert(SHARED_DEFINES, "HOLDFAST_HAVE_SECCOMP=1")
end
if paranoid_ssh then
  table.insert(SHARED_DEFINES, "HOLDFAST_PARANOID_SSH=1")
end

-- The dep-installed tool can be packed into a read-only squashfs image once per profile and shared by every
-- instance (instead of a copy per instance). Needs squashfs-tools (mksquashfs) and squashfuse on the host.
--   HOLDFAST_SQUASHFS=OFF predep       (or: premake5 gmake --no-squashfs)
newoption {
  trigger = "no-squashfs",
  description = "Build without squashfs tool images (dep-installed tools stay per-instance copies)",
}
local squashfs = true
local senv2 = os.getenv("HOLDFAST_SQUASHFS")
if senv2 == "OFF" or senv2 == "0" or senv2 == "off" then
  squashfs = false
end
if _OPTIONS["no-squashfs"] then
  squashfs = false
end
if squashfs then
  table.insert(SHARED_DEFINES, "HOLDFAST_SQUASHFS=1")
end
local SYSLIBS = { "pthread" }
if seccomp then
  table.insert(SYSLIBS, "seccomp")
end

-- Static core library: every translation unit under src/ except the executable
-- entry point (main.cpp), compiled once and linked by both the binary and the
-- unit tests.
project("holdfast_core")
  kind("StaticLib")
  language("C++")
  cppdialect("C++20")     -- -std=c++20 (no GNU extensions; was CMAKE_CXX_EXTENSIONS OFF)
  staticruntime("Off")
  targetdir("bin")
  includedirs({ "src" })
  files({ "src/**.cpp" })
  removefiles({ "src/main.cpp" })
  links(SYSLIBS)
  buildoptions(WARN)
  defines(SHARED_DEFINES)
  filter("configurations:release")
    optimize("Speed")
    defines({ "NDEBUG", "_FORTIFY_SOURCE=2" })
  filter("configurations:debug")
    optimize("Debug")
    symbols("On")
  filter({})              -- back to "all configs" for the -Werror toggle
  if werror then
    buildoptions({ "-Werror" })
  end

-- Common settings for the two executables (main binary + unit tests).
local function executable(name, srcs, with_relro)
  project(name)
    kind("ConsoleApp")
    language("C++")
    cppdialect("C++20")
    staticruntime("Off")
    targetdir("bin")
    includedirs({ "src" })
    files(srcs)
    links({ "holdfast_core" })
    links(SYSLIBS)
    buildoptions(WARN)
    defines(SHARED_DEFINES)
    if with_relro then
      linkoptions({ "-Wl,-z,relro,-z,now" })
    end
    filter("configurations:release")
      optimize("Speed")
      defines({ "NDEBUG", "_FORTIFY_SOURCE=2" })
    filter("configurations:debug")
      optimize("Debug")
      symbols("On")
    filter({})
    if werror then
      buildoptions({ "-Werror" })
    end
end

executable("holdfast", { "src/main.cpp" }, true)
executable("holdfast_tests", { "tests/test_main.cpp" }, false)
