# GitHub Actions sets both variables. Local builds are version 0, which never
# updates itself, so a build you're testing isn't replaced by the latest release.
import os

Import("env", "projenv")
projenv.Append(CPPDEFINES=[
    ("FW_VERSION", int(os.environ.get("FW_VERSION", "0"))),
    ("UPDATE_REPO", env.StringifyMacro(os.environ.get("GITHUB_REPOSITORY", ""))),
])
