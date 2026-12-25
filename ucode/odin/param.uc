// SPDX-License-Identifier: Apache-2.0
//
// odin.param: the parameter store from ucode. A thin client of the service
// odin-paramd on ubus; it loads no library and keeps no copy of the
// definitions, so it costs a script nothing but this file.
//
//   import * as param from 'odin.param';
//
//   let mode = param.get('WIFI_MODE');            // the value, null if unknown
//   let chan = param.get('WIFI_AP_CHAN', 36);     // with a fallback
//   let wifi = param.group('WIFI_');              // { MODE: 1, AP_SSID: 'odin', ... }
//   param.set('WIFI_MODE', 2) || warn(param.error(), '\n');
//   param.reset('WIFI_MODE');
//
//   // Changes, in a program that runs uloop:
//   param.listen('WIFI_*', (name, value, info) => { ... });
//
// Values of secret parameters are given like any other: a script that asks
// for a passphrase needs it. Do not print them.
//
// A function that fails returns null (set and reset: false) and leaves the
// reason for error().

import * as ubus from 'ubus';

const OBJECT = 'odin.param';

let conn;
let last_error;

function fail(text) {
	last_error = text;
	return null;
}

function bus() {
	conn ??= ubus.connect();
	if (!conn)
		return fail(`cannot reach ubus: ${ubus.error()}`);
	return conn;
}

function call(method, args) {
	if (!bus())
		return null;
	let reply = conn.call(OBJECT, method, args);
	if (reply == null)
		return fail(`${method} ${args.name ?? ''}: ${ubus.error()}`);
	last_error = null;
	return reply;
}

function request(name, component, more) {
	let args = { name, ...(more ?? {}) };
	if (component != null)
		args.component = component;
	return args;
}

// Use another ubus socket than the default one, or a connection the caller
// already has. Without a call to this, the first use connects.
export function connect(socket_or_connection) {
	conn = type(socket_or_connection) == 'string'
		? ubus.connect(socket_or_connection) : socket_or_connection;
	return conn ? true : (fail(`cannot reach ubus: ${ubus.error()}`), false);
};

// The reason of the last failure, null after a success.
export function error() {
	return last_error;
};

// Wait until the service is on the bus, at most `seconds` (default 10).
export function wait(seconds) {
	if (!bus())
		return false;
	let tries = (seconds ?? 10) * 10;
	for (let i = 0; i <= tries; i++) {
		if (length(conn.list(OBJECT)))
			return true;
		if (i < tries)
			system([ 'sleep', '0.1' ]);
	}
	fail('the parameter service is not on ubus');
	return false;
};

// Everything the service tells about one parameter: name, component, type,
// value, default (true if the value is the default), and the marks secret,
// read_only, reboot_required where they are set.
export function info(name, component) {
	return call('get', request(name, component, { reveal: true }));
};

// The value of a parameter; `fallback` (or null) if there is no such
// parameter or the service cannot be reached.
export function get(name, fallback, component) {
	let reply = info(name, component);
	return reply ? reply.value : fallback;
};

// All parameters whose name starts with `prefix` (all, if left out), as an
// object of name and value.
export function get_all(prefix, component) {
	let args = { reveal: true };
	if (component != null)
		args.component = component;
	let reply = call('list', args);
	if (!reply)
		return null;
	let out = {};
	for (let p in reply.params)
		if (prefix == null || index(p.name, prefix) == 0)
			out[p.name] = p.value;
	return out;
};

// Like get_all(), with the prefix taken off the names: group('WIFI_') gives
// { MODE: ..., AP_SSID: ... }.
export function group(prefix, component) {
	let all = get_all(prefix, component);
	if (!all)
		return null;
	let out = {};
	for (let name, value in all)
		out[substr(name, length(prefix))] = value;
	return out;
};

// Set a value. The service checks it against the definition, stores it and
// announces the change. True on success.
export function set(name, value, component) {
	return call('set', request(name, component, { value })) != null;
};

// Back to the default. True on success.
export function reset(name, component) {
	return call('reset', request(name, component)) != null;
};

// Call cb(name, value, info) for every change of a parameter whose name
// matches `pattern`: a name, a prefix ending in '*', or '*' for all. The
// program must run uloop. Returns the listener; keep it, and call its
// remove() to stop.
export function listen(pattern, cb) {
	if (!bus())
		return null;
	let listener = conn.listener(`${OBJECT}.${pattern}`, function(event, msg) {
		if (!msg?.name)
			return;
		// An event leaves the value of a secret out; ask for it.
		let value = exists(msg, 'value') ? msg.value : get(msg.name, null, msg.component);
		cb(msg.name, value, msg);
	});
	return listener ?? fail(`cannot listen: ${ubus.error()}`);
};
