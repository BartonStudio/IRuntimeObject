/** Describe v1 的结构化元数据。类型和编码允许业务扩展，未声明的格式为 undefined。 */
export type Metadata = null | boolean | number | string | Metadata[] | { [key: string]: Metadata };
export type Extensions = Record<string, Metadata>;

export interface DataTypeDescription {
  type: string;
  summary?: string;
  unit?: string;
  minimum?: number;
  maximum?: number;
  required?: boolean;
  nullable?: boolean;
  defaultValue?: Metadata;
  enumValues?: Record<string, string>;
  fields?: Record<string, DataTypeDescription>;
  items?: DataTypeDescription;
  typeRef?: string;
  alternatives?: DataTypeDescription[];
  extensions?: Extensions;
}

export interface DataFormat extends DataTypeDescription {
  encoding?: string;
}

export interface MemberDescription {
  name: string;
  summary: string;
  extensions?: Extensions;
}

export interface ChannelDescription extends MemberDescription {
  access: "unknown" | "read" | "write" | "readWrite";
  read?: DataFormat;
  write?: DataFormat;
  notification?: string;
}

export interface MethodDescription extends MemberDescription {
  args?: DataFormat;
  result?: DataFormat;
  behavior?: string;
}

export interface EventDescription extends MemberDescription {
  payload?: DataFormat;
}

export interface CapabilityDescription {
  id: string;
  version: number;
  bindings: Record<string, string>;
  extensions: Extensions;
}

export interface ObjectDescription {
  schemaVersion: 1;
  typeId: string;
  name: string;
  summary: string;
  version: string;
  tags: string[];
  channels: ChannelDescription[];
  methods: MethodDescription[];
  events: EventDescription[];
  types: Record<string, DataTypeDescription>;
  capabilities: CapabilityDescription[];
  extensions: Extensions;
}

function isMap(value: unknown): value is Record<string, unknown> {
  return value !== null && typeof value === "object" && !Array.isArray(value) && !(value instanceof Uint8Array);
}

/** 检查协议外层与可发现的名称，保留未知的扩展字段及自定义类型。 */
export function parseDescription(value: unknown): ObjectDescription {
  if (!isMap(value) || value.schemaVersion !== 1) {
    throw new Error("不支持的 IObject 描述版本");
  }
  if (["typeId", "name", "summary", "version"].some(k => typeof value[k] !== "string") ||
      !isMap(value.types) || !isMap(value.extensions) ||
      !Array.isArray(value.tags) || !value.tags.every(t => typeof t === "string") ||
      !Array.isArray(value.capabilities) || !value.capabilities.every(c =>
        isMap(c) && typeof c.id === "string" && typeof c.version === "number" && isMap(c.bindings) && isMap(c.extensions))) {
    throw new Error("IObject 描述结构无效");
  }
  for (const key of ["channels", "methods", "events"]) {
    const members = value[key];
    if (!Array.isArray(members) || !members.every(m =>
      isMap(m) && typeof m.name === "string" && m.name && typeof m.summary === "string")) {
      throw new Error("IObject 描述成员无效: " + key);
    }
  }
  return value as unknown as ObjectDescription;
}
