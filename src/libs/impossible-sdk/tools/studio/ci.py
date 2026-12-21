"""The last Build runs on the fork and upstream, with the failing jobs and steps, from GitHub's REST API.

Anonymous calls are limited to 60 an hour; GITHUB_TOKEN or GH_TOKEN, when set, is sent as a bearer token
and never printed. Runs are read only: nothing is re-run, cancelled or changed.
"""
import json
import os
import re
import urllib.error
import urllib.request

from common import ROOT, StudioError, run

API = "https://api.github.com"
UPSTREAM = "rizonesoft/ImpossibleSDK"


def _token(env=None):
    env = os.environ if env is None else env
    return env.get("GITHUB_TOKEN") or env.get("GH_TOKEN")


def fetch_json(url, env=None):
    request = urllib.request.Request(url, headers={"Accept": "application/vnd.github+json",
                                                   "User-Agent": "impossible-sdk-studio"})
    token = _token(env)
    if token:
        request.add_header("Authorization", f"Bearer {token}")
    try:
        with urllib.request.urlopen(request, timeout=30) as response:  # deadline: 30 s per call
            return json.loads(response.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        if exc.code == 403 and exc.headers.get("X-RateLimit-Remaining") == "0":
            raise StudioError("GitHub API rate limit reached; set GITHUB_TOKEN or wait for the reset") from None
        raise StudioError(f"GitHub API {exc.code} for {url}") from None
    except (urllib.error.URLError, TimeoutError) as exc:
        raise StudioError(f"GitHub API unreachable: {exc}") from None


def repo_of(remote_url):
    """owner/name from a GitHub remote URL, or None."""
    match = re.search(r"github\.com[:/]([^/\s]+)/([^/\s]+?)(?:\.git)?/?$", remote_url or "")
    return f"{match[1]}/{match[2]}" if match else None


def fork_repo(git=None):
    git = git or (lambda *a: run(["git", "-C", str(ROOT), *a], timeout=30))
    res = git("remote", "get-url", "origin")
    return repo_of(res.stdout.strip()) if res.returncode == 0 else None


def runs(repo, workflow="build.yml", count=5, fetch=fetch_json):
    data = fetch(f"{API}/repos/{repo}/actions/workflows/{workflow}/runs?per_page={count}")
    return [{"id": r["id"], "sha": r["head_sha"][:8], "event": r["event"], "status": r["status"],
             "conclusion": r.get("conclusion"), "created": r["created_at"], "url": r["html_url"],
             "title": r.get("display_title", "")} for r in data.get("workflow_runs", [])]


def failures(repo, run_id, fetch=fetch_json):
    """[(job, [failed steps])] of one run."""
    data = fetch(f"{API}/repos/{repo}/actions/runs/{run_id}/jobs?per_page=100")
    out = []
    for job in data.get("jobs", []):
        if job.get("conclusion") in ("failure", "timed_out"):
            steps = [s["name"] for s in job.get("steps", []) if s.get("conclusion") in ("failure", "timed_out")]
            out.append((job["name"], steps))
    return out


def report(repos, count=5, fetch=fetch_json):
    out = []
    for label, repo in repos:
        if not repo:
            out.append({"label": label, "repo": None, "runs": [], "error": "no GitHub remote"})
            continue
        try:
            got = runs(repo, count=count, fetch=fetch)
            for r in got[:1]:
                if r["conclusion"] in ("failure", "timed_out"):
                    r["failed"] = failures(repo, r["id"], fetch=fetch)
            out.append({"label": label, "repo": repo, "runs": got, "error": None})
        except StudioError as exc:
            out.append({"label": label, "repo": repo, "runs": [], "error": str(exc)})
    return out


def text(rep):
    lines = []
    for entry in rep:
        lines.append(f"{entry['label']}: {entry['repo'] or '-'}")
        if entry["error"]:
            lines.append(f"  {entry['error']}")
            continue
        if not entry["runs"]:
            lines.append("  no Build runs (are Actions enabled?)")
        for r in entry["runs"]:
            state = r["conclusion"] or r["status"]
            lines.append(f"  {r['created'][:16].replace('T', ' ')}  {r['sha']}  {state:<10} {r['event']:<8} {r['title'][:60]}")
            for job, steps in r.get("failed", []):
                lines.append(f"      failed: {job}: {', '.join(steps) or 'no failed step recorded'}")
    return "\n".join(lines)
