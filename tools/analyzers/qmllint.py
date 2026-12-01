"""qmllint QML linter."""

from __future__ import annotations

import glob
import os
import shutil
from typing import TYPE_CHECKING, ClassVar

from common.analyzer import AnalysisResult, AnalyzerBase
from common.logging import log_info, log_warn
from common.proc import run_captured

if TYPE_CHECKING:
    from pathlib import Path


def _supports_bare(candidate: str) -> bool:
    """qmllint 是不是 Qt 6 的（认 `--bare`）。

    ‼️ 判据只能是"它自己说支持"：`--bare` 是 Qt 6 才有的开关，而 Debian/Ubuntu 的
    `/usr/bin/qmllint` 是 **qtchooser** 转给 Qt 5 的，遇到不支持的长选项会**逐文件**报
    `Unknown option 'bare'` 并以非零退出 ⇒ 每个 QML 文件都被判成"有 issue"（本机实测 51/51）。
    版本号也不可靠（Qt 5 那版打印 `qmllint 1.0`），所以直接问 `--help`。
    """
    try:
        result = run_captured([candidate, "--help"])
    except OSError:
        return False
    return "--bare" in (result.stdout + result.stderr)


def _find_qmllint() -> str | None:
    """按优先级找**能用**的 qmllint（显式覆盖 → PATH → Qt 安装目录）。"""
    override = os.environ.get("QGC_QML_LINT")
    if override:
        if _supports_bare(override):
            return override
        log_warn(f"QGC_QML_LINT={override} 不支持 --bare（需要 Qt 6 的 qmllint），忽略")

    found = shutil.which("qmllint")
    if found and _supports_bare(found):
        return found

    # PATH 上那份用不了（多半是 qtchooser 的 Qt 5 版）⇒ 到 Qt 6 的安装位置找。
    candidates: list[str] = []
    for qtpaths in ("qtpaths6", "qtpaths"):
        query = shutil.which(qtpaths)
        if query:
            result = run_captured([query, "--query", "QT_INSTALL_BINS"])
            bins = result.stdout.strip()
            if bins:
                candidates.append(os.path.join(bins, "qmllint"))
    candidates.extend(sorted(glob.glob(os.path.expanduser("~/Qt/*/gcc_64/bin/qmllint"))))
    candidates.append("/usr/lib/qt6/bin/qmllint")

    for candidate in candidates:
        if candidate != found and os.path.isfile(candidate) and _supports_bare(candidate):
            log_info(f"Using {candidate}（PATH 上的 qmllint 不支持 --bare）")
            return candidate

    if found:
        log_warn("找到的 qmllint 不支持 --bare（Qt 6 才有），本轮跳过 QML lint - 见 install_hint")
    return None


class QmlLintAnalyzer(AnalyzerBase):
    """QML file linter."""

    name: ClassVar[str] = "qmllint"
    install_hint: ClassVar[str] = (
        "Install with: Qt SDK or 'sudo apt install qt6-declarative-dev-tools'"
    )

    def run(self, files: list[Path], fix: bool = False) -> AnalysisResult:
        qmllint = _find_qmllint()
        if qmllint is None:
            log_warn("qmllint not found (or too old) - skipping")
            log_info(self.install_hint)
            return AnalysisResult(tool=self.name, passed=True, output="Skipped")

        if not files:
            log_info("No QML files to lint")
            return AnalysisResult(tool=self.name, passed=True)

        log_info(f"Running qmllint on {len(files)} files...")

        issues_found = False
        files_with_issues: list[str] = []
        all_output: list[str] = []

        for file in files:
            result = run_captured([qmllint, "--bare", str(file)])

            output = result.stdout + result.stderr
            if output.strip():
                print(output)
                all_output.append(output)

            if result.returncode != 0:
                issues_found = True
                files_with_issues.append(self.relative_path(file))

        if issues_found:
            log_warn("QML lint issues found")

        return AnalysisResult(
            tool=self.name,
            passed=not issues_found,
            issues=len(files_with_issues),
            output="\n".join(all_output),
            files_checked=len(files),
            files_with_issues=files_with_issues,
        )
