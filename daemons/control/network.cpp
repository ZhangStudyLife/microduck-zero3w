#include "astra.hpp"
#include <stdexcept>
#ifdef ASTRA_ORT
#include <onnxruntime_cxx_api.h>
#include <openssl/sha.h>

namespace astra {
struct Network::Impl {
    Ort::Env env{ORT_LOGGING_LEVEL_ERROR,"63astra"};
    Ort::Session session{nullptr};
    Ort::MemoryInfo cpu=Ort::MemoryInfo::CreateCpu(OrtArenaAllocator,OrtMemTypeDefault);
    History input{};
    Legs output{};
    int64_t shape[2]{1,205}, result[2]{1,10};
    Ort::Value x=Ort::Value::CreateTensor<float>(cpu,input.data(),205,shape,2);
    Ort::Value y=Ort::Value::CreateTensor<float>(cpu,output.data(),10,result,2);
    explicit Impl(const std::string& file) {
        std::ifstream stream(file,std::ios::binary);
        std::string data{std::istreambuf_iterator<char>(stream),{}};
        unsigned char bytes[32];
        SHA256(reinterpret_cast<const unsigned char*>(data.data()),data.size(),bytes);
        std::ostringstream digest;
        for (auto b:bytes) digest<<std::hex<<std::setfill('0')<<std::setw(2)<<int(b);
        if (digest.str()!=hash) throw std::runtime_error("model hash");
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(1);
        options.SetInterOpNumThreads(1);
        session=Ort::Session(env,data.data(),data.size(),options);
        Ort::AllocatorWithDefaultOptions alloc;
        auto matches=[](const Ort::TypeInfo& type,int width) {
            auto tensor=type.GetTensorTypeAndShapeInfo();
            auto dims=tensor.GetShape();
            return tensor.GetElementType()==ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT &&
                dims.size()==2 && (dims[0]==1 || dims[0]==-1) && dims[1]==width;
        };
        if (session.GetInputCount()!=1 || session.GetOutputCount()!=1 ||
            std::string(session.GetInputNameAllocated(0,alloc).get())!="history" ||
            std::string(session.GetOutputNameAllocated(0,alloc).get())!="action" ||
            !matches(session.GetInputTypeInfo(0),205) || !matches(session.GetOutputTypeInfo(0),10))
            throw std::runtime_error("model signature");
    }
};
Network::Network(const std::string& file):impl(std::make_unique<Impl>(file)) {}
bool Network::infer(const History& history, Legs& action) {
    if (!std::isfinite(norm(history))) return false;
    const char* in="history";
    const char* out="action";
    impl->input=history;
    try {
        impl->session.Run(Ort::RunOptions{nullptr},&in,&impl->x,1,&out,&impl->y,1);
        action=impl->output;
        return std::isfinite(norm(action));
    } catch (const std::exception&) { return false; }
}
#else
namespace astra {
struct Network::Impl {};
Network::Network(const std::string&) { throw std::runtime_error("ONNX runtime unavailable"); }
bool Network::infer(const History&, Legs&) { return false; }
#endif
Network::~Network()=default;
}
