import { execSync } from 'child_process';
import { hvigor } from '@ohos/hvigor';
import { appTasks, OhosHapContext, OhosPluginId } from '@ohos/hvigor-ohos-plugin';

function resolveGitCommit(): string {
  try {
    const rev = execSync('git rev-parse --short HEAD', { encoding: 'utf8', stdio: ['ignore', 'pipe', 'ignore'] }).trim();
    if (!rev) { return 'dev'; }
    const dirty = execSync('git status --porcelain', { encoding: 'utf8', stdio: ['ignore', 'pipe', 'ignore'] }).trim();
    return dirty ? `${rev}-dirty` : rev;
  } catch {
    return 'dev';
  }
}

// The packager supplies the same day and commit it writes to the manifest.
// Direct IDE builds also stamp Beijing time and the local git commit.
hvigor.afterNodeEvaluate(node => {
  const context = node.getContext(OhosPluginId.OHOS_HAP_PLUGIN) as OhosHapContext;
  if (!context) { return; }
  const profile = context.getBuildProfileOpt();
  const date = hvigor.getParameter().getExtParam('hmdeskBuildDate') ??
    new Date(Date.now() + 8 * 60 * 60 * 1000).toISOString().slice(0, 10);
  const commit = hvigor.getParameter().getExtParam('hmdeskBuildCommit') ?? resolveGitCommit();
  const options = profile.buildOption ?? {};
  const ark = options.arkOptions ?? {};
  profile.buildOption = {
    ...options,
    arkOptions: { ...ark, buildProfileFields: { ...ark.buildProfileFields, BUILD_DATE: date, BUILD_COMMIT: commit } }
  };
  context.setBuildProfileOpt(profile);
});

export default { system: appTasks, plugins: [] };
