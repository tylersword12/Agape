# Puts the version number and repo name into the program when GitHub builds it.
import os

Import("env")  # noqa: F821

env.Append(CPPDEFINES=[  # noqa: F821
    ("FW_VERSION", os.environ.get("FW_VERSION", "0")),
    ("GITHUB_REPO", env.StringifyMacro(os.environ.get("GITHUB_REPOSITORY", ""))),  # noqa: F821
])
