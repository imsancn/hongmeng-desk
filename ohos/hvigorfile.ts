import { hvigor } from '@ohos/hvigor';
import { appTasks, OhosHapContext, OhosPluginId } from '@ohos/hvigor-ohos-plugin';

// The packager supplies the same day it writes to the manifest. Direct IDE
// builds also stamp Beijing time, independent of the build machine's locale.
hvigor.afterNodeEvaluate(node => {
  const context = node.getContext(OhosPluginId.OHOS_HAP_PLUGIN) as OhosHapContext;
  if (!context) { return; }
  const profile = context.getBuildProfileOpt();
  const date = hvigor.getParameter().getExtParam('hmdeskBuildDate') ??
    new Date(Date.now() + 8 * 60 * 60 * 1000).toISOString().slice(0, 10);
  const options = profile.buildOption ?? {};
  const ark = options.arkOptions ?? {};
  profile.buildOption = {
    ...options,
    arkOptions: { ...ark, buildProfileFields: { ...ark.buildProfileFields, BUILD_DATE: date } }
  };
  context.setBuildProfileOpt(profile);
});

export default { system: appTasks, plugins: [] };
