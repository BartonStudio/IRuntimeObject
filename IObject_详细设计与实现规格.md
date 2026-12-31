# IRuntimeObject 规则书与设计评估

> 本文描述当前静态库公开边界，以及暂停功能恢复前的最小对象内核。

## 1. 公开边界

`IObject` 是 C++20 静态库。安装后提供以下 11 个公共头。

- `<iobject/IRuntimeObject.hpp>`：对象拓扑、结构事件、`As<T>()` 查询与不透明数据通道读写契约；
- `<iobject/ObjectDescription.hpp>` 和 `<iobject/DescriptionBuilder.hpp>` 定义[原生 Describe v1](docs/describe.md)。通过可选的 `RegisterDescription` 登记类型级描述，使用 `IRuntimeObject::Describe()` 或会话的 `Describe` 操作查询。
- `<iobject/IRuntimeObjectPointer.hpp>`：可换绑透明指针节点契约；
- `<iobject/Runtime.hpp>`：创建节点、承载原生对象生命周期、`TypeBuilder<T>` 类型规则及可选原生数据读写适配的门面。
- `<iobject/RuntimeDomain.hpp>`：运行时域契约，自动持有唯一根锚点与桥接入口；
- `<iobject/RuntimeBridge.hpp>`：`RuntimeBridgeRoot` 与 `RuntimeSession` 远程桥接模型（不含传输与协议）。
- `<iobject/RuntimeBridgeProtocol.hpp>`：MessagePack 协议适配器 `RuntimeBridgePeer`，把一个传输连接映射到一个 `RuntimeSession`；消息格式与操作集见第 5.3 节。
- `<iobject/WebSocketServer.hpp>`：内置 WebSocket 传输服务端，按域名把连接路由到对应运行时域，见第 5.4 节。
- `<iobject/Executor.hpp>`：线程模型抽象 `Executor`、默认单线程实现 `SingleThreadExecutor` 及环境式事件循环入口（`Run`/`Post`/`Stop`/`IsOnLoopThread`/`UseExecutor`）。
- `<iobject/Logger.hpp>`：静态库日志输出设施，宿主可据此统一日志格式。

MessagePack 编解码由 vendored 的 msgpack11（`third_party/msgpack11/`，MIT）提供；WebSocket 传输依赖 vendored 的 websocketpp 与 standalone Asio（`third_party/websocketpp/`、`third_party/asio/`）。三者均为仅头文件依赖，以 `PRIVATE` include 方式编译进静态库，使用方无需另行安装。

`RuntimeObject` 是静态库 `src` 中的私有实现，不是公共类型，调用方不得包含或依赖它。`Runtime` 工厂以 `IRuntimeObject*` 返回节点；调用方负责对每个返回节点执行 `delete`。`Connect` 仅保存非拥有拓扑边，调用方管理节点生命周期。

`IRuntimeObject` 是运行时节点契约，不是业务类型的公开基类。外部业务类型不得继承并自行构造 `IRuntimeObject`，也不应实现其虚函数后直接接入拓扑；这会绕过框架的生命周期、拓扑和事件登记规则。业务类型应保持普通 C++ 类，通过 `Runtime` 工厂包装。该约定写在公开头文件的接口注释中；框架内部实现保留构造和接入节点的责任。

## 2. 基本术语

| 术语 | 含义 |
| --- | --- |
| 原生对象 | 业务定义的普通 C++ 对象，例如 `Device`、`Hero`。 |
| `IRuntimeObject` | 稳定的非模板运行时节点契约。 |
| `Runtime` | 仅含静态方法的公开创建门面。 |
| 纯运行时节点 | 由 `Runtime::make()` 创建、不承载原生对象的节点。 |
| `RuntimeDomain` | 运行时域；当前对应单一全局拓扑，自动持有根锚点与桥接入口。 |
| 根锚点 | 域持有的纯运行时根节点；其向下可达子树即远程可见范围。 |
| `RuntimeSession` | 一个远程连接对应的会话，持有句柄表与订阅表。 |
| `addr` | 协议中的对象标识，即 `RemoteObjectHandle`：对象指针的数值形式，同对象跨会话同值；仅在建立它的会话内有效。 |
| `RuntimeBridgePeer` | MessagePack 协议适配器，把一个传输连接映射到一个会话。 |
| `domain` | 域路由键，客户端 `Connect` 时用它握手；不是鉴权口令或服务类型。由集成方在构造 `WebSocketServer`（`BindDomain`）或 `RuntimeBridgePeer` 时指定。 |
| MessagePack 帧 | 一条自包含的 MessagePack map 文档；WebSocket 下一帧即一条消息。通道字节用 bin 类型原样传输。 |
| `subscription` | 远程事件和通道订阅 ID，无符号整数；事件帧凭它精确分发，`CancelEvent` 凭它取消订阅。 |
| `WebSocketServer` | 静态库内置的系统级 WebSocket 传输服务，不是域的成员、也不是对象树节点；按 `domain` 路由到各域的 `BridgeRoot()`。 |
| 远程客户端 | 只消费第 5.3 节协议的进程外程序，例如 `iobject-js`、Python 调试工具；不能改拓扑、不能释放对象、没有 `As<T>()`。 |
| `Executor` | 线程模型的统一抽象：保证已投递任务串行执行；业务代码不依赖具体模型。 |
| 事件循环 / 循环线程 | `Run()` 阻塞的那个线程；框架业务在该线程上串行执行，空闲时睡眠等待。 |
| 线程亲和断言 | Debug 下的检查：循环运行期间，`IRuntimeObject` 操作必须在循环线程执行。 |

## 3. Runtime 创建与承载规则

所有节点由 `Runtime` 创建，并以 `IRuntimeObject*` 返回：

- `Runtime::make()`：创建纯运行时节点，可作为对象拓扑的根节点；
- `Runtime::make<T>(args...)`：创建并持有新建 `T`；
- `Runtime::share(std::shared_ptr<T>)`：保留共享控制块；传入空 `shared_ptr` 返回 `nullptr`；
- `Runtime::ref(T&)`：仅借用对象，调用方负责原对象生命周期；
- `Runtime::fromPtr(T*, owned)`：适配遗留裸指针；`owned` 为真时节点被 `delete` 时会 `delete` 指针；传入 `nullptr` 返回 `nullptr`；
- `Runtime::makePointer()`：创建未绑定的 `IRuntimeObjectPointer`；
- `Runtime::makePointer(IRuntimeObject*)`：创建后立即尝试绑定目标；目标无效时仍返回未绑定指针节点。

普通节点的 `Release()` 解除节点的全部拓扑关系及其相关事件、数据通道订阅关系，不释放运行时节点或承载的原生对象。节点被调用方 `delete` 时，承载的原生对象才按相应持有策略处理。框架已提供单线程事件循环（`Executor`，见第 6 节）与线程亲和断言，但尚未提供 `DeleteLater` 延迟删除机制；后者作为事件循环之上的后续能力，用于处理回调栈中的销毁请求。

### 3.0 运行时调用栈与物理删除时机

当前框架的事件、拓扑操作和数据通道均为同步调用，并允许在回调中重入其他运行时操作。一次最外层 `Publish`、`SubscribeChannel`、`Connect`、`Disconnect`、`ReadData`、`WriteData` 或 `Invoke`，连同其同步触发的事件、数据回调、`SubscribeChannel` 传播及嵌套调用，共同构成一个运行时调用范围。

运行时调用范围尚未返回时，不得直接物理 `delete` 可能仍被本次调用访问的 `IRuntimeObject` 节点。特别是事件处理器、`ReadData` 接收器、原生对象的 `WriteData` / `Invoke` 实现、拓扑事件回调和同步传播过程中，都不应删除当前或相关拓扑/同步组成员；否则快照中的非拥有指针可能立即变成悬垂指针，导致未定义行为或同步只完成部分成员。

安全删除至少需要同时满足：

1. 当前最外层运行时调用及其全部同步嵌套回调已经返回；
2. 节点已经不再需要参与拓扑、订阅、数据同步或其他业务访问；
3. 调用方确认自己拥有该节点的唯一物理删除责任，且没有其他代码仍持有并访问它。

在当前模型中，业务方如需在回调栈中释放节点，应先记录待处理节点，等最外层运行时调用返回后，再执行 `Release()` 和 `delete`。事件循环（第 6 节）之上应增加 `DeleteLater` 一类的延迟删除机制：它只提交销毁请求，由事件循环在当前任务及其嵌套调用结束后执行 `Release()` 与物理 `delete`。该机制属于未来能力，当前接口不提供。

`Release()` 与 `delete` 始终是两个不同动作：`Release()` 负责退出 IRuntimeObject 系统，`delete` 负责销毁 C++ 节点及其按持有策略管理的原生对象。未来延迟删除所需的“待处理”状态是运行时内部调度细节，不作为当前公开 `Release()` 状态的一部分；当前不新增任何 `Queued` 枚举或相关接口。

### 3.1 透明指针节点

`IRuntimeObjectPointer` 是不拥有目标生命周期的可换绑节点。它通过 `Bind(IRuntimeObject*)` 绑定普通活动运行时节点，`Unbind()` 解除绑定，`GetBindObject()` 读取当前目标，`IsBound()` 查询状态；`Bind(nullptr)` 等同于 `Unbind()` 并成功。第一版拒绝绑定自身、另一指针节点、已 Release 的节点及不同运行时拓扑中的节点。

已绑定指针在**调用当次**透明转发 `SubscribeEvent`、`Publish`、`Invoke`、数据通道和拓扑查询/操作到目标；未绑定时返回对应失败或空结果，不缓存操作。指针不维护自己的处理器、订阅或拓扑边，换绑不会迁移或撤销先前经它建立在旧目标上的关系，调用方须自行管理 `RuntimeSubscription` 句柄。`Publish` 的 `data` 始终是事件载荷而非目标参数，不会被解引用；未绑定指针收到 `Publish(type, data, true)` 时事件不转发，但仍按接管语义 `delete data`。

`pointer->As<IRuntimeObjectPointer>()` 返回指针节点自身；其余 `pointer->As<T>()` 在已绑定时查询当前目标。普通节点将 pointer 用作 `Connect` 的 child 或 `SubscribeEvent` 的 source 参数时，也只在该次调用解引用当前目标：空指针节点失败，既有边与订阅不会随之后的 `Bind()` 改变。

目标 `Release()` 或析构时，运行时会自动解除全部指向它的指针绑定，避免悬垂指针；指针从不 `Release` 或 `delete` 目标。指针自身 `Release()` 只撤销绑定并停用该指针，不影响目标，也不产生 `Released` 事件；调用方仍须 `delete` 指针节点。

### 3.2 类型转换规则

`IRuntimeObject::As<T>()` 是唯一的原生对象类型查询入口：成功时返回非拥有的 `T*`，失败时返回 `nullptr`。`const IRuntimeObject::As<T>()` 返回 `const T*`，不会允许通过结果修改包装对象。纯运行时节点、未登记目标类型的节点与已 `Release()` 的节点均返回 `nullptr`。

每一种被包装的原生类型默认支持其自身：`Runtime::make<Hero>()` 创建的节点可直接 `As<Hero>()`。业务类可在类内部声明可选静态函数，集中登记额外对外暴露的类型：

```cpp
class Hero : public ICharacter {
public:
    static void RegisterTypes(iobject::TypeBuilder<Hero>& types) {
        types.As<ICharacter>();
        types.As<IWeapon>(&Hero::weapon);
        types.As<IEquipment>([](const Hero& hero) -> IEquipment* {
            return hero.equipment;
        });
    }
};
```

`RegisterTypes` 不存在也完全合法；框架只保留默认的原类型转换。类型规则在该源类型首次被包装时初始化一次。框架对“需要尝试转换时使用 `As<T>()`”采用统一调用约定：`IRuntimeObject::As<T>()` 用于被包装原生对象的公开类型投影；`RuntimeObjectEvent::data` 同样是事件载荷节点的只读 `IRuntimeObject` 视图，处理器通过 `event.data->As<T>()` 取得其包装的普通 C++ 类型。两者成功时返回非拥有指针，失败时均返回 `nullptr`：

- `types.As<Target>()` 登记原对象直接可转为 `Target*` 的关系，通常用于公开继承；
- `types.As<Target>(&Source::member)` 登记经由稳定成员地址取得的关系；成员地址在对象存活期间必须稳定，不应用于容器元素等可失效地址；
- `types.As<Target>(callable)` 登记自定义业务转换。回调同时接受 `Source&` 与 `const Source&`，并分别返回 `Target*` 与 `const Target*` 可兼容的值；可按对象状态返回 `nullptr`。

三种写法对调用方都是同一个 `As<Target>()` 语义，内部如何取得目标对象不影响查询端。每个源类型到同一目标类型最多登记一条规则；重复登记会抛出 `std::logic_error`，不会覆盖或依赖登记顺序。

该系统不是 schema、字符串类型系统、C++ 反射、动态 `invoke` 或转换链：框架不会自动枚举全部父类、成员或 `operator T*()`，也不会跨拓扑节点查找。需要公开的基类、组合成员或复杂转换必须在 `RegisterTypes` 中明确登记；用户定义的转换运算符可在自定义回调内自行调用。`As<T>()` 返回的是非拥有指针，不改变原生对象的生命周期，也不提供对象所有权提取。

### 3.3 数据通道

`IRuntimeObject::ReadData(DataChannelView channel, DataReceiver receiver) const` 提供同步的一次性不透明字节读取，`IRuntimeObject::WriteData(DataChannelView channel, ByteInput data)` 提供同步写入。通道是大小写敏感的业务字符串，例如 `"State"` 或 `"NetworkSnapshot"`；框架不维护全局通道表，也不会将通道解释为属性名、schema 或序列化格式。

原生类可选择实现同名成员函数，从而在被 `Runtime` 包装时自动接入：

```cpp
bool ReadData(iobject::DataChannelView channel,
              iobject::DataReceiver receiver) const;

bool WriteData(iobject::DataChannelView channel,
               iobject::ByteInput data);
```

两项能力相互独立：只实现读取、只实现写入或均不实现都不影响包装、拓扑、事件和 `As<T>()`。纯运行时节点、已 `Release()` 的节点、空通道、未实现对应能力、未知通道或原生类主动拒绝操作时，接口返回 `false`。`ReadData` 返回 `true` 表示同步调用接收器恰好一次，传入空 `ByteView` 同样是有效的成功结果；`WriteData` 返回 `true` 只表示原生对象已同步接受并处理输入，不承诺数据必然发生变化。

原生类还可选择实现可选钩子 `void BindRuntime(iobject::IRuntimeObject* self)`：框架在节点构造完成后以节点指针回调一次（绑定），并在节点析构前以 `nullptr` 再回调一次（解绑）。它让原生对象无需外部注入回调即可持有自身节点指针，从而直接 `self->Publish(...)`、`self->SubscribeEvent(...)` 等。持有（`make`/`share`）包装下对象与节点同生共死，`self` 全程有效；非持有（`ref`/`fromPtr`）包装下对象可能比节点长寿，对象应在解绑回调中清空保存的指针，解绑后不得继续使用。

`ByteView` 只在读取接收器调用期间有效；需要长期保留时，调用方必须在回调中复制字节，不能保存 `data()` 指针或视图。`ByteInput` 也只在 `WriteData` 当前调用期间有效；原生类若要长期保存输入必须自行复制。原生类自行决定数据组成与编码，框架不解释其内容。不要通过 `reinterpret_cast` 直接把含指针、`std::string`、容器或虚表的 C++ 对象内存暴露为跨边界数据。

数据读写与变化通知是刻意分离的两个业务动作。框架不会因业务直接调用 `WriteData` 返回成功而自动发布事件，也不会验证数据是否真实变化；原生对象在自身运行中直接修改成员变量时同样不会被框架自动感知。业务方确认某通道发生需要观察者处理的逻辑变化后，应显式发布：

```cpp
object->Publish(
    iobject::RuntimeEventTypes::DataChannelChanged,
    iobject::Runtime::make<iobject::DataChannelChangedEventData>("State"),
    true);
```

### 3.4 数据通道订阅

`SubscribeChannel` 的三个本地入口共享可选的末尾参数 `SubscribeFlags flags = SubscribeFlags::Default`，均返回需要持有的 `RuntimeSubscription`。以下示例分别演示三种入口。

```cpp
auto local = target->SubscribeChannel(source, channel);
auto mapped = target->SubscribeChannel(source, sourceChannel, targetChannel, iobject::SubscribeFlags::None);
auto link = iobject::SubscribeChannel(source, sourceChannel, other, targetChannel,
                                      iobject::SubscribeFlags::SyncOnInit);
```

`SubscribeFlags` 的底层类型是 `std::uint32_t`，支持 `|`、`&`、`|=` 和 `&=`。`Default` 当前等于 `SyncOnInit`（位 0），`None`（零）只登记关系。未知位、空端点、空通道、失效端点或跨拓扑调用返回失效句柄。指针端点只解引用一次，之后换绑不迁移已有订阅。

启用 `SyncOnInit` 时，先登记订阅，再沿新关系执行一次下述同步。源对象不广播，目标写入成功后通知下游。初始分支失败时解除新订阅并返回失效句柄，异常由句柄析构清理后继续传播。空字节是有效数据。迁移旧代码时，若初始化期间只需登记关系，应显式传入 `SubscribeFlags::None`。本次虚函数签名变更要求重新编译 C++ 依赖方。

后续同步只识别规范的变化通知通道同步只识别规范的变化通知：事件类型必须精确为 `RuntimeEventTypes::DataChannelChanged`，`event.data` 必须非空且 `event.data->As<DataChannelChangedEventData>()` 成功，并且事件源和载荷中的 `channel` 必须分别精确匹配登记的源对象与源通道。其他事件、空或错误载荷、以及通道不匹配均被静默忽略，不影响普通事件订阅。

每一条匹配关系在当前调用栈内依次执行“源 `ReadData` → 接收器恰好一次 → 目标 `WriteData`”。读取失败、接收器不是恰好一次、写入失败、端点在过程中 `Release` / 析构 / 失效，都会静默停止该分支。只有这三步都成功后，框架才会自动向目标发布带目标通道的规范 `DataChannelChanged`，使下游订阅继续同步；这项自动发布仅属于 `SubscribeChannel` 的成功同步过程，业务直接调用 `WriteData` 后仍须自行 `Publish` 变化事件。

单次通道变化传播维护独立的当前路径。某分支准备进入的目标已在其路径中时，框架会向 `std::cerr` 输出：

```text
[IObject] 数据通道同步截断：检测到重复节点
```

随后停止该分支。例如 `A -> B -> C -> B -> E` 在第二次进入 B 时终止，E 不会执行；兄弟分支彼此独立。事件派发的全局保险同样适用于其自动发布：最大嵌套深度为 32、单链路最大成功发布次数为 128。

`RuntimeSubscription` 的析构和幂等 `Cancel()` 均会解除通道订阅；源或目标 `Release` / 析构时也会自动解除，失效句柄的 `IsActive()` 返回 `false`。`SubscribeEvent` 与 `SubscribeChannel` 共用这一句柄模型。普通事件订阅者仍可在收到 `DataChannelChanged` 后自行检查通道并按需 `ReadData`；框架不直接向它们推送字节，不缓存数据，也没有版本号、错误对象或后台队列。原生读写逻辑、读取接收器和事件处理器抛出的 C++ 异常保持原样向调用方传播，异常策略由业务代码负责。

### 3.5 方法调用（Invoke）

`IRuntimeObject::Invoke(MethodView method, ByteInput args, DataReceiver result)` 提供同步、定向、命名的"命令/动作"调用：`method` 是业务方法名，`args` 与 `result` 均为不透明字节，框架不解释内容。它与数据通道（状态）和事件（通知）正交，是对象暴露"行为"的入口。

原生类可选择实现同名成员函数，从而在被 `Runtime` 包装时自动接入：

```cpp
bool Invoke(iobject::MethodView method,
            iobject::ByteInput args,
            iobject::DataReceiver result);
```

返回 `true` 表示方法存在且已执行，`result` 恰好一次回调（空字节表示无返回值）；返回 `false` 表示空 `method`、空 `result`、无调用能力、已 `Release()` 或原生类拒绝该方法。`args`/`result` 与数据通道一样仅在本次调用期间有效，需长期保留时原生类必须自行复制。

方法与数据、事件刻意分离，构成三条正交通道：`result` 字节是命令的"返回值"（点到点、同步回给调用方），`Publish` 是命令的"副作用/状态变化"（广播给订阅者、可同步可异步），数据通道是"状态"。一个命令可以只用其一、两者都用或都不用；命令引发的状态变化由业务方显式 `Publish(RuntimeEventTypes::DataChannelChanged, ...)` 完成，`Invoke` 自身绝不发布——配合 `BindRuntime`，原生对象可直接经 `self_->Publish(...)` 完成发布。

`Invoke` 是同步原语：处理器在当前调用栈内同步跑完，不得阻塞运行循环。涉及网络/磁盘等 I/O 的业务应把工作交给 worker 线程、立即返回"受理回执"，完成后经回投回到循环线程提交结果并发布；回投机制当前不在框架内，属于后续演进。

### 3.6 数据通道后续演进（未来设计）

当前本地同步保持同步、逐次、无状态：一次变化会立即读取源通道并写入目标，不保存字节、不压缩连续变化，也不向后台提交任务。以下能力仍未实现。

- **通道缓存**：为对象与通道保存最近一次成功读取的字节副本。它可在短暂不可读或远端断线时提供最后有效值，并让一次读取服务多个目标；同时必须定义内存上限、缓存失效与对象 `Release` 后的清理规则。
- **变更合并**：将同一对象、同一通道在一个未来事件循环批次内的多次连续变化压缩为最终状态，降低高频状态同步的读取、复制和写入开销。合并会丢失中间状态，因此只适用于状态快照，不能默认用于每次操作都必须可见的命令、日志或交易类通道。
- **异步任务队列**：把通道读取、写入和传播从当前发布调用栈延后到未来事件循环执行。它是控制长传播链、支持合并、优先级、跨线程与 `deleteLater()` 安全析构的基础；引入后必须明确执行顺序、可见时机、任务取消、失败与源/目标在任务执行前 `Release` 的行为。
- **远程传输与桥接**：远程代理、稳定对象身份映射与全局对象路径仍未实现；已实现的远程能力见第 5 节（域、会话、MessagePack 协议与内置 WebSocket 传输）。通道订阅已支持首个快照。当前传输不保证跨会话复用句柄，也没有顺序保证、重复投递、双向回环或权限语义；新增 Socket、共享内存、串口等载体时应沿用第 5.3 节协议与第 5.4 节的接入点，不能把本地 `SubscribeChannel` 的语义直接当成远程能力。

## 4. 拓扑规则与事件

```cpp
iobject::IRuntimeObject* root = iobject::Runtime::make();
iobject::IRuntimeObject* child = iobject::Runtime::make();
root->Connect("health", child);

// 在不再使用节点时，调用方负责释放。
delete child;
delete root;
```

- 拓扑是允许多父的 DAG；同级子名称唯一，`Connect` 以 `IRuntimeObject*` 建立双向索引的非拥有边；连接名称必须非空且不含 `.`，`child == nullptr`、自环或可形成间接环时返回 `false`；
- 父节点绝不 `delete` 子节点，调用方保有并管理节点；节点 `Release` 或析构时会自动解除全部相关拓扑边；
- 会形成环的 `Connect` 是原子失败：不改变现有边，也不发送事件；
- 默认 `overwrite == false`：重名连接返回 `false`，不改变关联且不发送事件；
- `overwrite == true`：通过环检测后先完成拓扑替换，再同步依次发送同名的 `ChildDisconnected`、`ChildConnected`；覆盖不销毁旧子节点。若同名旧 child 与新 child 是同一对象，则视为幂等成功：直接返回 `true`，不改变拓扑也不发送事件；
- 新名称连接成功后，先记录拓扑边，再同步发送 `ChildConnected`；
- `Disconnect` 只移除当前父节点的直接子边，且只接受非空、不含 `.` 的单层名称；`GetChildItem` 接受 `.` 分隔的相对向下路径并逐层查询，返回非拥有的 `IRuntimeObject*`；空路径、首尾点、连续点或任一层不存在时为 `nullptr`。当前不支持绝对路径、`.`、`..`、通配符或跨父查询，因为多父 DAG 不存在唯一父路径；
- `Release()` 第一次调用会先解除所有入边与出边，再为每条入边由原父节点、为每条出边由当前节点同步发送 `ChildDisconnected`；随后在清理订阅前发送一次 `Released`，最后清理全部订阅与本地处理器。重复调用安全。释放后不能再 `Connect`、注册处理器、观察或发布事件，查询结果为空；
- `delete` 未预先 `Release()` 的节点时，析构会执行同一释放流程并发送一次 `Released`；先 `Release()` 再 `delete` 不会重复发送；
- `GetChildren() const` 是只读查询，返回名称和非拥有 `IRuntimeObject*` 组成的快照，不暴露内部容器；其中指针在 `Disconnect`、`Release`、覆盖、子节点析构或父节点析构后失效；
- 成功 `Disconnect` 会在拓扑更新后同步发送 `ChildDisconnected`；业务方可通过 `Publish` 发布自定义字符串事件；
- `RuntimeEventTypes` 命名空间公开内置字符串常量：`ChildConnected`、`ChildDisconnected`、`DataChannelChanged`、`Released`。它们与业务自定义字符串完全共用 `RuntimeEventTypeView` 的唯一 API 和统一的字符串键匹配规则；
- `SubscribeEvent(source, type, handler)` 是唯一的事件登记接口，接受 `RuntimeEventTypes` 中的内置常量或自定义字符串。调用者是订阅者，source 是事件源，三者必须在同一运行时拓扑内且处于活动状态；监听自身也必须显式传入自身。字符串大小写敏感，空 source、type 或 handler 不会建立订阅，空字符串发布无操作；事件类型在内部复制保存，调用方传入的临时字符串可安全使用；
- `RuntimeObjectEvent::data` 是可空、非拥有的 `const IRuntimeObject*` 事件载荷视图，仅在当前同步回调期间有效，不得保存。需要取得具体事件数据时统一调用 `event.data->As<T>()`，不直接使用 `dynamic_cast`；该转换与普通运行时节点一致，支持原包装类型及其 `RegisterTypes` 规则。`ChildConnected` 与 `ChildDisconnected` 使用包装后的 `ChildEventData`，其中包含子边名称和非拥有 child 指针；`DataChannelChanged` 使用包装后的 `DataChannelChangedEventData`，其中包含发生逻辑变化的通道名称。业务载荷可通过 `Runtime::make<T>(...)` 构造。该事件只通知变化，观察者收到后应按需调用事件源的 `ReadData` 读取当前数据；
- `Publish(type, data, false)` 只借用非空 `data`，调用方仍负责其 `delete`；`Publish(type, data, true)` 从调用开始接管独占删除责任，在完整同步派发结束、未投递或处理器异常离开时均会 `delete data`。不得将同一指针重复以 `true` 交付，也不得将当前 `event.data` 以 `true` 交给嵌套 `Publish`；嵌套发布各自管理载荷，内层结束先析构内层载荷，不影响外层载荷；
- `Released` 表示节点已退出 IRuntimeObject 对象系统，实际发生在节点内存失效前。其 `source` 只可在当前回调中作地址身份比较，不应调用或保存；
- 其他事件的 `RuntimeObjectEvent::source` 也只应在处理器执行期间使用；
- 订阅关系直接保存 `EventHandler`，不再拆分本地处理器表与对象间观察关系；`SubscribeEvent(source, type, handler)` 原子建立一条订阅并返回可移动且不可复制的 `RuntimeSubscription`。句柄析构自动取消，也可调用幂等的 `Cancel()`；任一端 `Release` 或 `delete` 都会自动解绑，失效句柄的 `IsActive()` 返回 `false`；
- 发布按事件源和类型查找订阅快照，并同步执行各订阅保存的回调；没有登记回调的对象不会形成有效订阅，事件直接丢弃，不保存收件箱或队列；
- 处理器按 ID 顺序快照执行，处理器中增删处理器或取消订阅不破坏当前派发；普通 `Publish`、`Connect`、`Disconnect` 不捕获处理器异常，处理器不得向框架抛出 C++ 异常；`Release` / 析构路径仅为析构安全而吞掉异常。框架核心仍假定单线程访问（不自动把操作投递到事件循环；`Executor` 与线程亲和断言见第 6 节），不是全局事件总线，也没有内置异步队列；
- 同一最外层事件及其同步嵌套发布共享私有派发上下文。若当前活跃路径重复出现相同的 `(事件源指针, 事件类型)`，框架输出诊断并截断该次待发布事件；不禁止自订阅或双向订阅；
- 同一事件链最大嵌套发布深度为 32、最大成功发布次数为 128。第 33 层或第 129 次待发布事件会向 `std::cerr` 输出中文诊断并被截断；此前已完成的派发不回滚，调用正常返回。

## 5. 远程桥接

本节是远程桥接的完整规格：域与会话模型、MessagePack 消息协议、传输接入与客户端契约全部在此描述，没有其它配套协议文档。分层为「传输层 → 协议适配器 `RuntimeBridgePeer` → `RuntimeSession` → 对象树」，上层不感知下层。

### 5.1 域与根锚点

- `RuntimeDomain` 对应当前单一全局拓扑，构造时自动创建并持有纯运行时根锚点（`RootAnchor()`）与唯一 `RuntimeBridgeRoot`（`BridgeRoot()`）；第一版每个进程只应存在一个 `RuntimeDomain` 实例，多实例共享同一全局拓扑且跨"域"关系不会被阻止。
- 节点域归属唯一且终身不变：活动 `IRuntimeObject` 在同一时刻只属于一个域，生命周期内不可迁移。当前单域如此；未来多域时 `Connect`、`SubscribeEvent`、`SubscribeChannel` 与指针 `Bind` 均执行同域校验，跨域失败。
- 根锚点在域及桥接服务存活期间不得 `Release` 或 `delete`（约定，不加运行时分支）。销毁顺序：先关闭全部 `RuntimeSession`，再销毁业务对象，最后销毁域。
- 远程可见范围是从根锚点沿 `Connect` 向下可达的子树；未接入子树的域内对象远程不可见、不可查。可见范围约束发现，不约束已建立的访问：对象被 `Disconnect` 移出子树后，已持有句柄的远程端在对象 `Release` 前仍可访问它。可见性只由拓扑接入决定，不采用类静态 `Export()`、对象自声明导出或根对象 `Export`/`Unexport` 注册表（这些方案已否决），也不支持全域扫描。
- 远程端不能 `Connect`/`Disconnect`/`Release`/`As<T>`：拓扑与生命周期只由 C++ 管理。

### 5.2 会话与句柄

- `RuntimeSession` 由 `RuntimeBridgeRoot::OpenSession()` 创建（根锚点不可用时返回 `nullptr`），方法对应远程端接口：`RootObject()`（根锚点句柄）、`ResolveRootChild`（对应 JS `runtime.Root.GetChildItem`）、`ResolveChild`、`GetChildren`、`Describe`、`ReadData`/`WriteData`、`Invoke`、`SubscribeEvent`/`SubscribeChannel`/`CancelEvent`、`HasObject`、`Close`/`IsOpen`。
- 会话为被引用对象登记 `RemoteObjectHandle`（协议中称 `addr`），取对象指针的数值形式：同一对象在任何会话中都是同一数值，经多条路径到达也返回同一句柄；未在本会话登记或已失效的数值不会被解析。句柄 `0` 是无效哨兵值：解析未命中、无效句柄参数、会话关闭后的查询均返回 `0`。对象 `Release` 或析构后句柄立即失效；会话关闭时全部句柄与订阅失效。
- 会话经一个私有中继节点登记全部远程订阅（满足订阅者必须是 `IRuntimeObject` 的既有规则）；对象 `Release` 时远程订阅者能收到 `Released` 通知。
- `EventPayloadData` 直接携带事件字节。通道变化事件在派发时读取源通道，读取成功则携带字节快照。两种载荷各有自己的格式，按对应的事件或通道描述解码。

### 5.3 消息协议与适配器

`RuntimeBridgePeer`（`<iobject/RuntimeBridgeProtocol.hpp>`）把一个传输连接映射到一个 `RuntimeSession`。传输层每收到一条完整 MessagePack 消息就调用 `ReceiveMessage(ByteView)`，适配器把请求翻译成 `RuntimeSession` 调用，经构造时传入的 `SendCallback(ByteView)` 发回响应帧与事件帧；帧字节只在 `SendCallback` 调用期间有效，需要留存的传输层必须自行复制。`Close()` 关闭会话且幂等，传输断开等价于隐式 `Close`。适配器非线程安全，调用必须发生在循环线程（见第 6 节）。

#### 5.3.1 编码、帧与信封

- 一条消息 = 一个自包含的 MessagePack **map** 文档；WebSocket 承载下一帧即一条消息，流式传输未来可用 4 字节大端长度前缀 + 文档。单条消息上限 1 MiB，超过回 `MalformedMessage`（`id: 0`）并关闭连接。
- 协议无版本字段，未识别字段一律忽略。
- 上行请求必含 `op`（操作名字符串）与 `id`（客户端自选无符号整数，会话内唯一即可）；下行响应回显 `id` 并含 `ok`，成功带结果字段、失败带 `error`；下行事件不含 `id`，含 `event`，借此与响应区分。
- `id`、`addr`、`subscription` 均为无符号整数，协议承诺不超过 2^53（JS `number` 可无损承载）；`0` 是无效哨兵，正常消息不出现。唯一例外：`MalformedMessage` 在无法从畸形请求提取 `id` 时以 `id: 0` 回应。
- 数据通道的 `data`、`Invoke` 的 `args`/`result` 都是 MessagePack bin，框架不解释其内容；空 bin 是合法结果。

#### 5.3.2 操作集（11 个）

| 操作 | 关键字段 | 成功响应 |
| --- | --- | --- |
| `Connect` | `domain` | `root`（根锚点 `addr`） |
| `GetChildItem` | `addr`、`childId`（非空、不含 `.` 的单层名） | 回显 `childId`，返回子对象 `addr` |
| `GetChildren` | `addr` | `children`: `[{name, addr}]` |
| `Describe` | `addr` | `description` 为直接嵌入的 [Describe v1](docs/describe.md) 元数据 map |
| `ReadData` | `addr`、`channel` | `data`: bin |
| `WriteData` | `addr`、`channel`、`data`: bin | 空 |
| `Invoke` | `addr`、`method`、`args`: bin | `result`: bin（空 bin 表示无返回值） |
| `SubscribeEvent` | `addr`、`type` | `subscription` |
| `SubscribeChannel` | `addr`、`channel`、可选 `flags` | `subscription`，启用首推时另有 `data`（bin） |
| `CancelEvent` | `subscription` | 空，事件与通道共用 |
| `Close` | 无 | 空，随后服务端关闭会话与连接 |

一次典型往返：

```text
→ { "op": "Connect", "id": 1, "domain": "demoviewer" }
← { "id": 1, "ok": true, "root": 1745238901234561 }
→ { "op": "GetChildItem", "id": 2, "addr": 1745238901234561, "childId": "World" }
← { "id": 2, "ok": true, "childId": "World", "addr": 1745238901234562 }
→ { "op": "ReadData", "id": 3, "addr": 1745238901234562, "channel": "Snapshot" }
← { "id": 3, "ok": true, "data": <bin> }
```

操作细则：

- 连接后第一条必须是 `Connect`；握手前其它 op 回 `SessionNotEstablished`。域名由集成方在构造 `WebSocketServer`（`BindDomain`）或 `RuntimeBridgePeer` 时传入（`RuntimeDomain` 本身没有名字属性）；请求域名不匹配回 `DomainNotFound` 并关闭连接；重复 `Connect` 回 `OperationFailed` 但不关闭连接。
- `addr` 必须经 `Connect` 或 `GetChildItem`/`GetChildren` 在本会话登记后才可用；未登记、已失效或属于别的会话的数值均不接受。
- `childId` 为空或含 `.` 回 `MalformedMessage`，名称未命中回 `ObjectNotFound`。
- `ReadData`/`WriteData`/`Invoke`/`SubscribeEvent`/`SubscribeChannel` 先查 `addr` 有效性，无效回 `AddrInvalid`；有效但对象拒绝、通道未知或方法不存在回 `OperationFailed`。
- `Invoke` 不自动发布事件；命令引发的状态变化由业务显式 `Publish(RuntimeEventTypes::DataChannelChanged, ...)` 完成，客户端观察结果要么经 `result`、要么经订阅的事件。
- `CancelEvent` 对从未存在或已显式取消的 ID 回 `SubscriptionInvalid`；对象 `Release` 时被内核自动取消的订阅仍算已登记，再次取消回 ok（幂等从简）。

- `SubscribeChannel` 按对象与通道名过滤，默认 `flags=1`，显式 `0` 只接收后续变化。标志须为不含未知位的 uint32，通道名不得为空，否则返回 `MalformedMessage`。初值读取失败时撤销新订阅并返回 `OperationFailed`。初值与订阅 ID 位于同一响应，首次读取期间重入产生的更新在响应后发送。后续只推送读取成功的 `DataChannelChanged`。普通 `SubscribeEvent` 保持原语义。

#### 5.3.3 事件下行帧

```text
← { "event": "DataChannelChanged", "subscription": 864197523, "addr": 1745238901234562, "channel": "Snapshot", "data": <bin> }
```

- `event` 是与 C++ 侧完全一致的事件类型字符串（内置常量或业务自定义）；`subscription` 供客户端精确分发；`addr` 是事件源对象。
- `channel` 始终存在，仅 `DataChannelChanged` 为非空通道名，其余事件为空字符串。
- 普通事件订阅的 `data` 可选。`DataChannelChanged` 在派发当次对源对象 `ReadData` 该通道成功时携带字节快照；空 bin 合法，应判断字段存在性而非长度。读失败或其它事件类型不携带，客户端须回退主动 `ReadData`。判定规则见 5.2 末条。
- 没有订阅者的事件不产生任何帧；通用事件载荷不传输。对象 `Release` 时订阅者收到 `Released` 帧（`channel` 为空），此后该 `addr` 的一切操作回 `AddrInvalid`。

#### 5.3.4 错误

```text
← { "id": 4, "ok": false, "error": { "code": "AddrInvalid", "message": "addr 已失效或不存在" } }
```

| code | 触发场景 |
| --- | --- |
| `MalformedMessage` | 非 map、缺 `op`/`id`、字段类型错、超 1 MiB；能提取 `id` 则回显，否则 `id: 0` |
| `UnknownOp` | `op` 不在上述 11 个操作内 |
| `DomainNotFound` | `Connect` 的 `domain` 不匹配；随后关闭连接 |
| `SessionNotEstablished` | 握手成功前发送了其它 op |
| `ObjectNotFound` | `childId` 未命中 |
| `AddrInvalid` | `addr` 无效、已失效或不属于本会话 |
| `SubscriptionInvalid` | 订阅 ID 从未存在或已被显式取消 |
| `OperationFailed` | 对象操作返回 `false`、重复 `Connect` 等 |

`message` 是人读诊断文本，客户端不得解析。会话终结后全部 `addr` 与订阅失效，服务端不再发送帧；重连即全新会话，旧 `addr` 与订阅不可复用，需重新发现对象并重新订阅。

#### 5.3.5 实现约束

- 适配器只做消息翻译与错误映射，不持有传输；`addr` 实现为对象指针数值（`reinterpret_cast<std::uint64_t>`），非自增分配，会话按登记制管理可用性。
- `DataChannelChanged` 的 `data` 快照在每次远程订阅事件上都会产生，没有按需开关；高频大流量通道需留意开销。
- 协议不含鉴权、加密与版本号；`domain` 只是路由键，鉴权由宿主或传输层负责。

### 5.4 传输接入

两种方式复用同一个 `RuntimeBridgePeer` 与第 5.3 节协议，只替换承载：

**内置 WebSocket（外部工具、跨进程客户端）**

```cpp
#include <iobject/WebSocketServer.hpp>

iobject::WebSocketServer ws(iobject::WebSocketServer::Config{.port = 9002});
ws.BindDomain(domain);   // domain.Name() 作为路由键，可多次调用注册多棵对象树
```

- 构造即启动监听与后台 io 线程；启动失败不抛异常，用 `IsRunning()` 查询。析构或 `Stop()` 关闭全部连接与远程会话、回收后台线程，幂等。
- 后台线程不直接触碰对象树：收到帧后经 `iobject::Post` 封回循环线程再调 `RuntimeBridgePeer::ReceiveMessage`，发送同样在循环线程完成。
- 一个实例可服务多个域；会话由它 `Connect` 的那个域的 `BridgeRoot()` 开出，不同域的对象互不可见。客户端地址为 `ws://127.0.0.1:9002`，握手 `domain` 必须与 `BindDomain` 注册的名字一致。

**WebView2 内嵌桥接（宿主前端）**

- 由宿主的 `shin::host::WebviewBridge` 提供（不是 IObject 公共 API）：构造时接管本进程运行时域并注册上行消息回调。
- 上行：JS `window.chrome.webview.postMessage({type:"iobject"}, [msgpack 帧 ArrayBuffer])` → `RuntimeBridgePeer::ReceiveMessage`。
- 下行：适配器 `SendCallback` → `WebviewShell::SendBinary` → `PostSharedBufferToScript`，JS 侧收 `sharedbufferreceived` 事件。
- 不占端口、不起 WebSocket 服务；协议与 `Connect{domain}` 完全不变，`domain` 取自宿主运行时域的 `Name()`。宿主已把 IObject 事件循环挂到 WebView2 消息泵，构造/析构/收帧都在宿主 UI 线程，无需跨线程投递。

**自建传输**：只需在两个点接线——收到完整消息时调 `ReceiveMessage(ByteView)`，在 `SendCallback` 里把 `ByteView` 写出；帧边界由传输层负责。必须保证调用发生在循环线程，或按上述方式封回。

### 5.5 远程客户端契约

`iobject-js`（`third_party/IObject/js/`）是协议的标准客户端实现，其它语言客户端按同一契约对接：

```ts
const client = await IObjectClient.connect("ws://127.0.0.1:9002", { domain: "demoviewer" });
const root = client.root;
const world = await root.getChildItem("World");
const bytes = await world.readData("Snapshot");
const sub = await world.subscribe("DataChannelChanged", (ev) => { /* ev.data 可选 */ });
await sub.cancel();
await client.close();
```

- `IObjectClient.connect(url, {domain, ...})` 握手成功后暴露 `root`；`domain` 必填且与服务端路由键一致。
- `RemoteObject`：`getChildItem(name)`、`getChildren()`、`describe()`、`readData(channel)`、`writeData(channel, bytes)`、`invoke(method, args)`、`subscribe(type, handler)`，每次调用对应 5.3.2 节的一个操作。
- `Subscription`：`id`、`isActive`、`cancel()`（幂等）。
- 错误统一抛出 `IObjectError`，`err.code` 即 5.3.4 的错误码，`err.message` 只用于展示。
- `ev.data` 可能缺失，客户端必须有 `readData` 回退路径；重连后需重新发现对象并重新订阅。

## 6. 事件循环与线程模型

框架提供环境式事件循环与可插拔线程模型，用于把 `IRuntimeObject` 业务串行到单个"循环线程"上执行，避免多线程并发冲突。它与业务代码解耦：业务仍是同步调用，框架核心不自动把操作投递到事件循环。

### 6.1 执行器抽象

`Executor` 是线程模型的统一抽象，唯一契约是"已投递任务串行执行"（一次一个、FIFO）：

```cpp
class Executor {
public:
    virtual void Post(std::function<void()> task) = 0;   // 任意线程投递
    virtual void Run() = 0;                               // 阻塞当前线程跑循环
    virtual void Stop() noexcept = 0;                     // 请求停止
    virtual bool IsOnExecutionThread() const = 0;         // 是否在循环线程
    virtual bool Drain() { return false; }                // 宿主自有循环集成用
};
```

### 6.2 默认单线程模型

`SingleThreadExecutor` 是默认实现：`Run()` 阻塞调用线程（通常就是 `main`），空闲时在条件变量上睡眠等待、不空转；`Post()` 任意线程投递并唤醒；`Stop()` 执行完当前任务后返回、丢弃剩余排队任务。

### 6.3 环境式入口

业务与外部类只认几个自由函数，不认具体线程模型；不设置线程模型时使用懒初始化的 `SingleThreadExecutor`：

```cpp
void Run();                              // 阻塞跑循环
void Post(std::function<void()> task);   // 任意线程投递
void Stop() noexcept;                    // 请求停止
bool IsOnLoopThread();                   // 是否在循环线程
void UseExecutor(std::unique_ptr<Executor> executor);  // 换线程模型（须在 Run 前调用）
```

### 6.4 不自动投递与线程亲和

框架核心（`Connect`/`Publish`/`ReadData`/`WriteData`/`Invoke`/`SubscribeEvent` 等）**不自动**把操作投递到事件循环，仍在调用线程同步执行；调用方经 `Post` 把跨线程入口（前端消息、worker 结果）投进循环，进入循环后的业务直接同步跑。

远程传输同样受此约束：`WebSocketServer` 的后台 io 线程收到帧后必须经 `iobject::Post` 封回循环线程才能调用 `RuntimeBridgePeer::ReceiveMessage`；宿主若把事件循环挂到 UI 消息泵（如 WebView2 内嵌桥接），收帧本来就发生在循环线程，无需再投递。

为把"靠纪律"升级为"可验证"，框架在 Debug（未定义 `NDEBUG`）下于全部公开运行时操作入口（`Connect`/`Disconnect`/`SubscribeEvent`/`SubscribeChannel`/`Publish`/`Release`/`ReadData`/`WriteData`/`Invoke`/`GetChildItem`/`GetChildren`/`Describe`）做线程亲和断言：事件循环正在运行（循环线程非空）且当前线程不是循环线程时，向 `stderr` 输出诊断并 `abort()`；循环线程为空（未 `Run`）时放行，故现有单线程同步代码零影响；Release 下断言被编译掉、零开销。

## 7. 构建、安装与使用

构建目标是 `IObject`，项目内可使用别名 `IObject::IObject`。安装会导出 CMake 包，外部项目可使用：

```cmake
find_package(IObject CONFIG REQUIRED)
target_link_libraries(client PRIVATE IObject::IObject)
```

安装内容仅包括静态库、上述 11 个头文件和 CMake package 配置。msgpack11、websocketpp 与 standalone Asio 已随静态库编译，使用方无需安装第三方依赖。内部工厂桥接位于 `iobject::detail`，仅为模板门面链接静态库所需，调用方不应直接依赖。

## 8. 当前拓扑实例与多域演进

当前只有一个进程内全局 `RuntimeTopology`（函数局部 `static` 指针指向堆对象，刻意永不析构以规避静态析构顺序问题），所有 `Runtime` 工厂创建的节点均接入该单一全局拓扑。节点创建时会缓存一个非拥有的 `RuntimeTopology* topology_`，后续 `Connect`、`Disconnect`、查询与释放均直接通过该指针访问拓扑；该缓存不改变当前公开 Runtime API、DAG 规则、事件或生命周期。

未来可由全局 `RuntimeDomainManager` 管理多个 `RuntimeDomain`，每个域独立持有一个 `RuntimeTopology`。届时连接仅允许发生在同一域；跨域 `Connect` 的第一版应返回 `false`，跨域引用留待后续模型解决。域的生命周期必须晚于其中所有节点的析构，因此节点保存的非拥有 `topology_` 指针在节点存活期间始终有效。这是规划，当前尚未实现多域管理或跨域规则。

缓存 `topology_` 只消除了每次操作重新取得全局单例的间接访问，不能解决 `RuntimeTopology::rebuildIncoming()` 在每次拓扑变更时全图重建入边索引的性能问题；该问题需要独立的数据结构优化。

`RuntimeDomain`、`RuntimeSession`、协议适配器 `RuntimeBridgePeer` 与内置传输 `WebSocketServer` 均已实现第一版，规则见第 5 节。多个 `RuntimeDomain` 共享同一全局拓扑的现状不变；`WebSocketServer` 提供的域名路由只是连接分发，不改变拓扑规则。

## 9. 当前边界与后续规划

当前内核包含：**`IRuntimeObject` 契约 + 私有静态库实现 + `Runtime` 创建门面 + 显式 `As<T>()` 类型转换 + 不透明数据通道读写 + 命名方法调用（`Invoke`）+ 命名非拥有拓扑 + 对象级结构事件 + 远程桥接（`RuntimeDomain` / `RuntimeSession` / `RuntimeBridgePeer` 协议适配器 + `WebSocketServer` 内置传输）+ 事件循环与线程模型（`Executor` / `SingleThreadExecutor` + 环境式入口 + Debug 线程亲和断言）**。

命名方法调用（`Invoke`）已实现为最小同步原语：失败统一回 `OperationFailed`，不区分"方法不存在"与"执行失败"，也不携带结构化结果。事件循环已实现为环境式单线程模型（`Executor` / `SingleThreadExecutor`，业务不自动投递）；属性、动态访问、`DeleteLater`、更完整的方法/命令模型（统一 `Error` / `Result`、稳定对象 ID 与路径、批量变更、来源上下文）及更多线程模型实现（`Inline` / `Hosted` / 每域线程池）仍是后续工作。示例目录 `example/`：`01_WrappingTest` 演示创建方式、承载策略与调用方 `delete` 节点；`02_TopologyTest` 演示拓扑连接与查询；`03_EventTest` 演示事件订阅与发布；`04_TypeConversionTest` 演示 `RegisterTypes` 与 `As<T>()`；`05_DataChannelTest` 演示可选原生 `ReadData`、空数据和失败路径；`06_DataChannelChangeTest` 演示数据变化通知；`07_PointerTest` 演示透明指针节点；`08_SubscribeChannelTest` 演示通道订阅同步；`09_RemoteBridgeTest` 演示域、会话与句柄；`10_MessagePackProtocolTest` 演示协议适配器的进程内回环往返；`11_InvokeTest` 演示方法调用（命令）与异步业务；`12_ExecutorTest` 演示事件循环、环境式入口与循环线程上的 IRuntimeObject 业务；`13_WebSocketHost` 演示内置 WebSocket 服务的启动与域绑定。`example/` 均不是自动化单元测试；自动化测试位于 `tests/`（CTest）。

事件发布 API 的现行名称是 `Publish`；曾有将其重命名为 `PublishEvent`、并新增 `PublishChannel` 成员函数与自由函数以封装标准通道变化通知的设计提案，但尚未实施，不作为现行规则。

### 9.1 后续演进路线

以下能力均未实现，是上述"后续工作"的展开规划，不改变当前最小内核。引入前必须先定义线程、错误、生命周期与身份语义，不直接叠加到现有同步内核上。

**多域与跨域引用**（现状见第 8 节）

- `RuntimeDomainManager`：全局管理多个 `RuntimeDomain`，每个域拥有独立 `RuntimeTopology`，并保证域晚于其中节点析构；
- `DomainId`：稳定标识运行时域，供 API、事件、诊断与持久化内容区分节点所属域；
- 域内稳定对象 ID 索引：按域维护 `RuntimeObjectId -> IRuntimeObject*`（或受控句柄），支撑可靠解析、事件与后续同步；
- `ExternalObjectRef`：跨域引用的显式模型，不把跨域对象直接加入当前域的 DAG。
- 第一版多域中 `Connect` 仅允许同域节点，跨域连接返回 `false`。

**事件系统后续议题**

- 异步队列、延迟投递、跨线程调度与执行器绑定；
- 按事件类型、路径或条件筛选订阅；
- 父子层级自动传播、冒泡与捕获阶段；
- 事件取消、阻止传播与事件优先级；
- 更丰富、可版本化的事件负载与结构化变更记录；
- 批量操作的事件合并、事务提交边界与回滚通知；
- 变更来源、关联 ID、同步回环抑制、审计上下文与权限上下文；
- 面向远程同步、序列化和重放的事件顺序、幂等性与版本协议。

**三梯队能力规划**

第一梯队（同步与响应的基础）：稳定对象身份与寻址——同时定义不可变的 `RuntimeObjectId` 与人类可读的 `RuntimeObjectPath`，建议接口 `GetId()` / `GetPath()` / `ResolvePath(std::string_view)`，名称对象拓扑不能替代稳定 ID；统一 `Error` / `Result`，明确失败原因与目标位置（当前 `Connect` / `Disconnect` 的 `bool` 只覆盖最小结构操作）；属性、方法与可观察状态，在错误与生命周期规则明确后再设计，属性变更事件与属性系统一起引入，不从旧的公开 `RuntimeObject` 设计恢复接口。

第二梯队（安全传播变化）：批量变更与事务边界——聚合一组结构或状态修改，使订阅者在提交后看到完整状态，初版只定义提交边界与事件聚合，跨对象回滚交给后续命令系统；变更来源与调用上下文——定义 `ChangeOrigin`、调用者与关联 ID，支持同步回环抑制、审计和规则过滤；命令模型——将 `ConnectChildCommand`、`DisconnectChildCommand` 及未来的状态修改封装为可验证、可执行、可记录的业务意图，命令历史不塞进 `IRuntimeObject`。

第三梯队（扩展运行时生态）：属性元数据与结构化序列化；并发、线程与执行器模型；场景、同步协议、规则、状态机、调度、通知与统计。

推荐实施顺序：

```text
稳定身份与路径
  -> Error / Result
  -> 对象访问、方法与属性语义
  -> 批量变更与 ChangeContext
  -> 命令、权限、审计、撤销重做
  -> 元数据、并发、序列化与同步生态
```
