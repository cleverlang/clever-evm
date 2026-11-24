// SPDX-License-Identifier: MIT
// The ERC-20 and swap benchmark contracts (bench/cases.py): a plain ERC-20 token and a
// Uniswap V2-style constant-product pair whose swap pulls the input token with transferFrom
// and pays the output with transfer (two CALLs into token contracts).
pragma solidity ^0.8.20;

contract Token {
    mapping(address => uint256) public balanceOf;                       // slot 0
    mapping(address => mapping(address => uint256)) public allowance;   // slot 1
    uint256 public totalSupply;                                         // slot 2

    event Transfer(address indexed from, address indexed to, uint256 value);
    event Approval(address indexed owner, address indexed spender, uint256 value);

    function transfer(address to, uint256 v) external returns (bool) {
        uint256 b = balanceOf[msg.sender];
        require(b >= v, "balance");
        unchecked { balanceOf[msg.sender] = b - v; }
        balanceOf[to] += v;
        emit Transfer(msg.sender, to, v);
        return true;
    }

    function transferFrom(address from, address to, uint256 v) external returns (bool) {
        uint256 a = allowance[from][msg.sender];
        require(a >= v, "allowance");
        if (a != type(uint256).max) allowance[from][msg.sender] = a - v;
        uint256 b = balanceOf[from];
        require(b >= v, "balance");
        unchecked { balanceOf[from] = b - v; }
        balanceOf[to] += v;
        emit Transfer(from, to, v);
        return true;
    }

    function approve(address s, uint256 v) external returns (bool) {
        allowance[msg.sender][s] = v;
        emit Approval(msg.sender, s, v);
        return true;
    }
}

contract Pair {
    Token public token0;      // slot 0
    Token public token1;      // slot 1
    uint112 public reserve0;  // slot 2, low 112 bits
    uint112 public reserve1;  // slot 2, next 112 bits

    event Swap(address indexed sender, uint256 amountIn, uint256 amountOut, address indexed to);

    function swap(uint256 amountIn, uint256 minOut, address to) external returns (uint256 out) {
        require(token0.transferFrom(msg.sender, address(this), amountIn), "pull");
        (uint256 r0, uint256 r1) = (reserve0, reserve1);
        uint256 inWithFee = amountIn * 997;
        out = inWithFee * r1 / (r0 * 1000 + inWithFee);
        require(out >= minOut, "slippage");
        require(token1.transfer(to, out), "pay");
        reserve0 = uint112(r0 + amountIn);
        reserve1 = uint112(r1 - out);
        emit Swap(msg.sender, amountIn, out, to);
    }
}
