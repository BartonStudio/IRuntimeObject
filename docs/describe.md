# IObject 原生自描述 v1

对象通过可选的静态函数 `RegisterDescription(DescriptionBuilder&)` 声明公开接口。框架在第一次包装业务类型时构建描述。查询仅读取元数据，不执行方法，不触发业务通道读取，不创建子节点。

## 注册和读取

```cpp
#include <iobject/Runtime.hpp>

struct Counter {
    static void RegisterDescription(iobject::DescriptionBuilder& d) {
        using namespace iobject::schema;
        d.TypeId("example.counter").Name("Counter").Summary("计数器").Version("1");
        d.Type("Count", Type("uint32").Range(0, 100));
        d.Channel("value", "当前计数", iobject::ChannelAccess::ReadOnly,
                  MsgPack(Ref("Count"))).notification = "changed";
        d.Method("Set", "调整计数", MsgPack(Ref("Count")), Void(), "command");
        d.Event("changed", "新的计数", MsgPack(Ref("Count")));
        d.Capability("example.counter", 1, {{"get", "value"}, {"set", "Set"}});
        d.Extension("example.display", iobject::MetadataValue::Map{{"compact", true}});
    }

    // ReadData、Invoke 及事件发布逻辑由业务类实现。
};

std::unique_ptr<iobject::IRuntimeObject> node(iobject::Runtime::make<Counter>());
auto desc = node->Describe();
auto* method = desc->FindMethod("Set");
```

- `Runtime::make/ref/share/fromPtr` 对相同包装类型共享只读快照。无声明的活动对象和纯节点返回非空的空描述。已释放对象及未绑定的指针节点返回空指针。指针节点每次查询当前目标。
- 在对象循环线程调用 `Describe()`。返回值为 `std::shared_ptr<const ObjectDescription>`，可以在节点释放后继续持有。查询结果中的成员指针以描述的生命周期为限。
- 成员名称区分大小写。通道、方法、事件可以重名。同一类别中拒绝重名和空名。类型可前向引用，构建时检查类型引用、数组元素、备选项和区间。Builder 成员函数返回的引用只用于紧接着补充该条目的信息。
- 可以只写 `d.Method("Play", "开始播放")`。省略格式表示未知，`Void()` 表示明确无参数、返回空字节或无载荷。未列出的操作仍由原有业务实现判断。描述不授予访问权限，也不自动绑定处理函数。
- `typeId` 由业务方定义，`name` 是显示名。拓扑上的挂载名由 `GetChildren` 返回。实例值请读取业务通道。

## 远程协议

在 Connect 后，使用当前会话的根句柄或经 GetChildItem、GetChildren 登记的句柄。下例用 JSON 展示 MessagePack 帧的结构。

```json
{"op":"Describe","id":7,"addr":42}
```

```json
{
  "ok": true,
  "id": 7,
  "description": {
    "schemaVersion": 1,
    "typeId": "example.minimal",
    "name": "Minimal",
    "summary": "只提供部分描述",
    "version": "1",
    "tags": [],
    "channels": [],
    "methods": [{"name": "Play", "summary": "开始播放"}],
    "events": [],
    "types": {},
    "capabilities": [],
    "extensions": {}
  }
}
```

`description` 直接嵌入响应 map。JS 使用 `await node.describe()`，Python 使用 `await client.describe(addr)`。未握手返回 `SessionNotEstablished`，缺失或格式错误的地址返回 `MalformedMessage`，失效或未登记的地址返回 `AddrInvalid`。旧服务端可能返回 `UnknownOp`。客户端应保留手动调用能力。

| 字段 | 含义 |
| --- | --- |
| `schemaVersion` / `version` | 自描述协议版本 / 业务接口版本 |
| `channels[]` | `name`、`summary`、`access`（`unknown/read/write/readWrite`）及可选的 `read`、`write` 格式。可单独设置写格式。`notification` 省略表示未知，空串表示不通知，非空为事件名 |
| `methods[]` | `name`、`summary`、可选的 `args`、`result` 格式及 `behavior`（如 `query`、`command`、`async`、`task`） |
| `events[]` | `name`、`summary`、可选的 `payload` 格式。同名通道和事件可能有不同的字段 |
| `types` | 命名类型表。`ref` 类型使用 `typeRef` 指向本表。递归展开时需处理循环引用 |
| `capabilities[]` | 唯一的 `id`、正整数 `version`、角色到成员名称的 `bindings` 及扩展。消费方应识别版本并核对绑定后再使用 |
| `extensions` | 业务自定义数据，支持 null、布尔值、数值、文本、数组和字符串键的 map。跨 JS 使用的精确大整数可存为字符串 |

C++ 格式由 `DataFormat{encoding, schema}` 表示。传输时 `encoding` 与 `type` 在同一层。例如 `{"encoding":"msgpack","type":"uint32","minimum":0,"maximum":100}`。通道、方法两端和事件可各自使用不同的编码。嵌套结构使用 `object.fields`、`array.items`、`oneOf.alternatives`。`required` 默认 true，`nullable` 默认 false。字段可声明 `summary`、`unit`、`minimum`、`maximum`、`defaultValue`、`enumValues` 及扩展。

能力声明和扩展允许自定义。v1 只传递这些信息。遇到未知版本、类型或编码时，保留原始描述和字节，避免根据成员名自动执行操作。

## 升级

本次新增虚函数会改变 C++ ABI。重新编译静态库和所有调用方。同步构建 `js` 包并更新调试器。原有的通道和方法列表查询改用一次 Describe，列表项的简短说明字段为 `summary`。原始读写、调用和订阅的帧格式保持不变。
