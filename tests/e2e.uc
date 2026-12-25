// SPDX-License-Identifier: Apache-2.0
// The ucode client against the running service. Run by tests/e2e.sh:
//   ucode -L <repo>/ucode tests/e2e.uc <ubus socket>

import * as param from 'odin.param';
import * as uloop from 'uloop';
// Generated from tests/data/wifi.yaml; a name it does not define fails here.
import { WIFI_CHAN, WIFI_MODE, WIFI_MODE_STATION, WIFI_OPTS,
         WIFI_OPTS_HIDE_THE_NETWORK_NAME } from 'wifi_params';

let failures = 0;

function check(what, ok) {
	if (!ok) {
		warn(`FAILED (ucode): ${what}; error: ${param.error()}\n`);
		failures++;
	}
}

check('connect', param.connect(ARGV[0]));
check('wait', param.wait(5));

check('get', param.get('WIFI_CHAN') == 36);
check('get of an unknown name', param.get('NOPE') == null && param.error() != null);
check('get with a fallback', param.get('NOPE', 7) == 7);
check('set', param.set('WIFI_CHAN', 40) && param.error() == null);
check('get after set', param.get('WIFI_CHAN') == 40);
check('set refused', param.set('WIFI_CHAN', 300) == false && param.error() != null);
check('set a string', param.set('WIFI_SSID', 'from ucode'));
check('set a secret', param.set('WIFI_PASS', 'quiet'));
check('a secret is readable', param.get('WIFI_PASS') == 'quiet');
check('set a float', param.set('WIFI_TXPWR', 7.5) && param.get('WIFI_TXPWR') == 7.5);

check('generated names', param.get(WIFI_CHAN) == 40);
check('generated values', param.set(WIFI_MODE, WIFI_MODE_STATION) && param.get(WIFI_MODE) == 2);
check('generated bits', param.set(WIFI_OPTS, WIFI_OPTS_HIDE_THE_NETWORK_NAME) && param.get(WIFI_OPTS) == 2);

let i = param.info('WIFI_PASS');
check('info', i?.secret == true && i.type == 'String' && i.default == false);

let all = param.get_all('WIFI_');
check('get_all', length(all) == 6 && all.WIFI_SSID == 'from ucode');
let wifi = param.group('WIFI_');
check('group', wifi?.CHAN == 40 && wifi.SSID == 'from ucode' && wifi.PASS == 'quiet');
check('get_all of nothing', length(param.get_all('ZZZ_')) == 0);

check('reset', param.reset('WIFI_CHAN') && param.get('WIFI_CHAN') == 36);
check('reset of an unknown name', param.reset('NOPE') == false);

// Changes arrive through uloop.
uloop.init();
let seen = [];
let listener = param.listen('WIFI_*', (name, value, info) => {
	push(seen, { name, value, secret: info.secret ?? false });
	if (length(seen) == 2)
		uloop.end();
});
check('listen', listener != null);
uloop.timer(100, () => {
	param.set('WIFI_CHAN', 44);
	param.set('WIFI_PASS', 'louder');
});
uloop.timer(5000, () => uloop.end());
uloop.run();
check('two events', length(seen) == 2);
check('event of a plain value', seen[0]?.name == 'WIFI_CHAN' && seen[0].value == 44);
check('event of a secret carries the value for the script',
      seen[1]?.name == 'WIFI_PASS' && seen[1].value == 'louder' && seen[1].secret);

// Leave the store as the shell part expects it.
param.reset('WIFI_CHAN');
param.reset('WIFI_TXPWR');
param.reset(WIFI_MODE);
param.reset(WIFI_OPTS);
param.set('WIFI_SSID', 'a b');
param.set('WIFI_PASS', 'hush');
param.set('WIFI_TXPWR', 12.5);

print(failures ? `ucode client: ${failures} check(s) failed\n` : 'ucode client: all checks passed\n');
exit(failures ? 1 : 0);
