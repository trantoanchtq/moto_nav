const { getDefaultConfig } = require('expo/metro-config');

const config = getDefaultConfig(__dirname);

// Node v22 strip-types requires explicit `.ts` in relative imports while Metro prefers extension-less.
config.resolver.resolveRequest = (context, moduleName, platform) => {
  if (/\.tsx?$/.test(moduleName) && moduleName.startsWith('.')) {
    const stripped = moduleName.replace(/\.tsx?$/, '');
    try {
      return context.resolveRequest(context, stripped, platform);
    } catch {
      // Fall through to default Metro resolver
    }
  }
  return context.resolveRequest(context, moduleName, platform);
};

module.exports = config;
