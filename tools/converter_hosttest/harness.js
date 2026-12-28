// Runs the zigbee2mqtt converter against the real herdsman libraries, one JSON
// question per line on stdin, one answer per line on stdout. See test_converter.py.
//
//   {"op":"set","key":K,"value":V,"builds":[45],"group":false}
//       -> {"frames":[hex, ...],"state":{...}} or {"error":"...","frames":[what went out before it]}
//   {"op":"get","key":K,"builds":[45]}   -> {"frames":[...],"reads":[[4,5],...]}
//   {"op":"heard","lamp":1,"frame":hex,"cluster":61184}  -> {"state":{...}}
//   {"op":"exposes","build":45}          -> {"names":[...],"list":[...]}
const path = require('node:path');
const readline = require('node:readline');
const {Zcl} = require('zigbee-herdsman');
const zhc = require('zigbee-herdsman-converters');

const file = path.resolve(process.argv[2]);
const definition = zhc.prepareDefinition ? zhc.prepareDefinition(require(file)) : require(file);
const raw = require(file);

const HUB = {seq: 0};
const frame = (cluster, command, payload, general) => {
    HUB.seq = (HUB.seq + 1) & 0xff;
    const f = Zcl.Frame.create(general ? Zcl.FrameType.GLOBAL : Zcl.FrameType.SPECIFIC, Zcl.Direction.CLIENT_TO_SERVER, true, undefined,
        HUB.seq, command, cluster, payload, {}, 0);
    return f.toBuffer().toString('hex');
};

// herdsman tells the two apart by the name of their class.
class Endpoint { constructor(io, device) { Object.assign(this, io, {ID: 1, device}); } getDevice() { return this.device; } }
class Group { constructor(io, members) { Object.assign(this, io, {groupID: 9, members}); } }

class Device {
    constructor(build, id) {
        this.modelID = 'TS0505B';
        this.manufacturerName = '_TZ3210_b8jdosxo';
        this.softwareBuildID = build ? `v1.${build}s3.3` : undefined;
        this.ieeeAddr = `0x${id}`;
        this.endpoints = [];
    }
}

const target = (q, out) => {
    const io = {
        command: async (cluster, command, payload) => { out.frames.push(frame(cluster, command, payload, false)); },
        read: async (cluster, attributes) => {
            out.reads.push(attributes);
            out.frames.push(frame(cluster, 'read', attributes.map((attrId) => ({attrId})), true));
        },
        write: async (cluster, attributes) => {
            out.frames.push(frame(cluster, 'write', Object.entries(attributes).map(([id, {value, type}]) =>
                ({attrId: Number(id), dataType: type, attrData: value})), true));
        },
    };
    const members = q.builds.map((b, i) => new Endpoint(io, b === 'other' ? {modelID: 'LCT001', manufacturerName: 'other'} : new Device(b, i)));
    return q.group ? new Group(io, members) : members[0];
};

const lamps = {};        // the hub drops a message with a number it has just seen from the same lamp
const lampEndpoint = (id) => (lamps[id] ??= new Endpoint({deviceIeeeAddress: `0x${id}`}, new Device(45, id)));
const ops = {
    set: async (q) => {
        const out = {frames: [], reads: []};
        const c = raw.toZigbee.find((x) => x.key?.includes(q.key));
        if (!c) return {error: `no converter for ${q.key}`};
        const meta = {message: {[q.key]: q.value}, state: {}, options: {}, mapped: raw, publish: () => {}, device: undefined};
        try {
            const res = await c.convertSet(target(q, out), q.key, q.value, meta);
            return {...out, state: res?.state ?? {}};
        } catch (error) {
            return {error: String(error.message ?? error), frames: out.frames};
        }
    },
    get: async (q) => {
        const out = {frames: [], reads: []};
        const c = raw.toZigbee.find((x) => x.key?.includes(q.key));
        await c.convertGet(target(q, out), q.key, {});
        return out;
    },
    heard: async (q) => {
        const heard = lampEndpoint(q.lamp);
        const buf = Buffer.from(q.frame, 'hex');
        const header = Zcl.Header.fromBuffer(buf);
        const f = Zcl.Frame.fromBuffer(q.cluster, header, buf, {});
        const specific = header.isSpecific;
        const command = f.command.name;
        let data = f.payload;
        let type = `command${command[0].toUpperCase()}${command.slice(1)}`;
        if (!specific) {
            type = {readRsp: 'readResponse', report: 'attributeReport'}[command] ?? command;
            data = {};
            for (const r of f.payload) if (r.status === undefined || r.status === 0) data[r.attrId] = r.attrData;
        }
        const msg = {data, type, cluster: f.cluster.name, endpoint: heard, device: heard.getDevice(), linkquality: 1,
            meta: {zclTransactionSequenceNumber: header.transactionSequenceNumber}};
        const state = {};
        for (const c of raw.fromZigbee.filter((x) => x.cluster === msg.cluster && [x.type].flat().includes(type))) {
            Object.assign(state, await c.convert(raw, msg, () => {}, {}, {state, device: msg.device}));
        }
        return {type, state};
    },
    exposes: async (q) => {
        const list = raw.exposes(new Device(q.build, 1), {});
        return {names: list.map((e) => e.property ?? e.name), json: JSON.stringify(list).length, list};
    },
    definition: async () => ({model: definition.model, keys: raw.toZigbee.flatMap((c) => c.key ?? [])}),
};

const main = async () => {
    for await (const line of readline.createInterface({input: process.stdin})) {
        let answer;
        try {
            const q = JSON.parse(line);
            answer = await ops[q.op](q);
        } catch (error) {
            answer = {error: String(error.message ?? error)};
        }
        process.stdout.write(`${JSON.stringify(answer)}\n`);
    }
};
main();
