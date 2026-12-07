#ifndef __REQUEST_H
#define __REQUEST_H

#include <cassert>
#include <vector>
#include <functional>

using namespace std;

namespace ramulator
{

class Request
{
public:
    bool is_first_command;
    long addr;
    // long addr_row;
    vector<int> addr_vec;
    // specify which core this request sent from, for virtual address translation
    int coreid;

    enum class Type
    {
        READ,
        WRITE,
        REFRESH,
        POWERDOWN,
        SELFREFRESH,
        EXTENSION,
        COMP, // only used for OoOwindow
        MAX
    } type;

    enum class Destination
    {
        MEM,
        PIM,
        MAX
    } destination = Destination::MEM;

    long arrive = -1;
    long depart = -1;
    function<void(Request&)> callback; // call back with more info

    //NOTE(dongjae.lee@kaist.ac.kr): Used for cache eviction
    Request(long addr, Type type, int coreid = 0)
        : is_first_command(true), addr(addr), coreid(coreid), type(type),
        callback([](Request& req){}) {
            assert(type != Type::MAX);
        }

    //NOTE(dongjae.lee@kaist.ac.kr): Used for CPU -> $, DRAM, PIM
    Request(long addr, Type type, function<void(Request&)> callback, int coreid = 0, Destination destination = Destination::MAX)
        : is_first_command(true), addr(addr), coreid(coreid), type(type), 
        callback(callback), destination(destination) {
            assert(type != Type::MAX);
            assert(destination != Destination::MAX);
        }

    //NOTE(dongjae.lee@kaist.ac.kr): Used for refresh
    Request(vector<int>& addr_vec, Type type, function<void(Request&)> callback, int coreid = 0)
        : is_first_command(true), addr_vec(addr_vec), coreid(coreid), type(type), 
        callback(callback) {
            assert(type != Type::MAX);
        }

    Request()
        : is_first_command(true), coreid(0) {
            assert(false && "TYPE 2 - Not verified whether this type of constructor is used or not");
        }
};

} /*namespace ramulator*/

#endif /*__REQUEST_H*/

